import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { pathToFileURL } from "node:url";

import { buildViewModel, escapeHtml, formatAgeShort, formatCountdown, renderFlowchartSvg, renderSummaryRibbon } from "../console/app.mjs";
import { dexMoodForState, renderDexSvg } from "../console/dex.mjs";
import { installPlugin, uninstallPlugin } from "../scripts/install.mjs";
import { signMessage } from "../src/auth.mjs";
import { createAdapterServer, renderMarkdownToHtml } from "../src/server.mjs";
import { AdapterStore } from "../src/store.mjs";
import { BRIDGE, KEYRING, listenLocal, loadFixture, postJson } from "./_helpers.mjs";

const EXAMPLE_DIR = path.join(BRIDGE, "examples/second-device");

function listFilesRecursive(dir) {
  const out = [];
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) out.push(...listFilesRecursive(full));
    else out.push(full);
  }
  return out;
}

test("console routes & offline hub docs serve zero-CDN HTML/CSS/JS with nosniff and reject traversal", async () => {
  const store = new AdapterStore({ keyring: KEYRING });
  const srv = await listenLocal(createAdapterServer({ store }));

  try {
    const htmlRes = await fetch(`${srv.base}/`);
    assert.equal(htmlRes.status, 200);
    assert.equal(htmlRes.headers.get("x-content-type-options"), "nosniff");
    assert.match(await htmlRes.text(), /CLAW-NX \/\/ CONTROL TOWER CONSOLE/);

    const css = await (await fetch(`${srv.base}/console/styles.css`)).text();
    assert.match(css, /@media \(prefers-reduced-motion: reduce\)/);
    assert.equal((await fetch(`${srv.base}/console/app.mjs`)).status, 200);

    /* Offline hub doc pages render server-side Markdown with zero CDN links. */
    const codelab = await (await fetch(`${srv.base}/codelab.html`)).text();
    assert.ok(codelab.includes('href="/readiness.html"'));
    assert.doesNotMatch(codelab, /cdn\.jsdelivr\.net/);
    assert.match(codelab, /<h1>QNX 8\.0 Codelab/);
    assert.doesNotMatch(renderMarkdownToHtml("Hello </script><script>alert(1)</script>"), /<script>/i);

    assert.equal((await fetch(`${srv.base}/console/..%2Fsrc%2Fstore.mjs`)).status, 403);
    assert.equal((await fetch(`${srv.base}/console/index.html%00.css`)).status, 403);
  } finally {
    await srv.close();
    store.close();
  }
});

test("console projection distinguishes room_incident, weather, stale/missing outdoor, disconnect, escalations, and Dex SVGs", () => {
  const store = new AdapterStore({ keyring: KEYRING });
  try {
    store.ingest(loadFixture("capability_manifest.json"), 1000);
    store.ingest(loadFixture("obs_esp8266_room.json"), 10050);
    store.ingest(loadFixture("obs_outdoor_fresh.json"), 12050);
    store.ingest(loadFixture("cmd_buoy_warning1.json"), 25005);
    store.ingest(loadFixture("receipt_buoy_applied.json"), 25045);

    const state = store.getRoomState(30000);
    const inv = store.getDeviceInventory(30000);
    const hist = store.getEventHistory({ limit: 20 });
    const esc = { config: { agent_model: "openclaw/bernie", ha_entity_id: "light.penny_s_lamp", lamp_active: true }, deliveries: [], clears: [] };

    const vmRoom = buildViewModel({ connected: true, state, inventory: inv, history: hist, escalations: esc, refMonoMs: 30000 });
    assert.equal(vmRoom.mood, "room_incident");
    assert.equal(vmRoom.incident.classification.text, "[ROOM INCIDENT]");
    assert.match(vmRoom.incident.countdown, /10\.0s remaining/);
    assert.match(vmRoom.incident.localResponse, /receipt applied/);
    assert.equal(vmRoom.outdoor.badge.text, "[FRESH]");
    assert.equal(vmRoom.escalation.lampLabel, "PENNY'S LAMP");
    assert.equal(vmRoom.escalation.lampActive, true);
    const route = (agent_model) => buildViewModel({ connected: true, state, escalations: { config: { live_delivery: true, agent_model, bernie_route: agent_model === "openclaw/bernie" } } }).escalation.agentModel;
    assert.match(route("openclaw/main"), /Blocked/);
    assert.equal(route("openclaw/bernie"), "openclaw/bernie");
    assert.match(vmRoom.dexSvg, /<svg[\s\S]*HOT ROOM FAULT[\s\S]*<\/svg>/);

    const flowRoom = renderFlowchartSvg(vmRoom);
    assert.match(flowRoom, /QNX 8\.0 DETERMINISTIC RTOS PLANE/);
    assert.match(flowRoom, /OPENCLAW AGENT PLANE/);
    assert.match(flowRoom, /PENNY&#39;S LAMP/);
    const ribbonRoom = renderSummaryRibbon(vmRoom);
    assert.match(ribbonRoom, /LAMP REQUEST RECORDED/);

    /* Active incident must NOT be masked behind unavailable/NO SIGNAL when sensors go stale. */
    assert.equal(dexMoodForState(store.getRoomState(45000), true), "room_incident");

    /* Disconnect marks adapter disconnected, QNX UNKNOWN, and freezes countdown. */
    const vmDisc = buildViewModel({ connected: false, state, inventory: inv, history: hist, refMonoMs: 31000 });
    assert.equal(vmDisc.mood, "disconnected");
    assert.match(vmDisc.statuses.adapter.text, /DISCONNECTED/);
    assert.match(vmDisc.statuses.qnx.text, /UNKNOWN/);
    assert.equal(vmDisc.incident.countdown, "UNKNOWN (ADAPTER DISCONNECTED)");

    /* Weather case + stale outdoor + ack + helpers + SVG coverage */
    const weatherCmd = loadFixture("cmd_buoy_warning1.json");
    weatherCmd.revision = 2;
    weatherCmd.idempotency_key = "ev1-rev2-weather";
    weatherCmd.params.classification = "weather";
    store.ingest(signMessage(weatherCmd, KEYRING), 31000);

    const vmWeather = buildViewModel({ connected: true, state: store.getRoomState(32000), inventory: inv, history: hist, refMonoMs: 32000 });
    assert.equal(vmWeather.mood, "weather");
    assert.equal(vmWeather.incident.classification.text, "[WEATHER — NOT ROOM FAULT]");

    const vmStale = buildViewModel({ connected: true, state: store.getRoomState(620000), inventory: inv, history: hist, refMonoMs: 620000 });
    assert.match(vmStale.outdoor.badge.text, /STALE.*NEVER COOLING/);

    store.ingest(loadFixture("ack_buoy_touch.json"), 33000);
    const stAcked = store.getRoomState(34000);
    assert.equal(formatCountdown(stAcked.active_incident, 34000, true), "CANCELLED (ACKED)");
    assert.equal(dexMoodForState(stAcked, true), "acked");
    assert.equal(formatAgeShort(4.8), "4.8s ago");
    assert.equal(escapeHtml("a'b\"<>&"), "a&#39;b&quot;&lt;&gt;&amp;");

    for (const mood of ["calm", "room_incident", "weather", "acked", "unavailable", "disconnected"]) {
      const svg = renderDexSvg(mood);
      assert.match(svg, /^<svg /);
      assert.match(svg, /<\/svg>$/);
    }
  } finally {
    store.close();
  }
});

test("clean-host install, secrets exclusion, second-device extension, replay/outage, and clean uninstall", async () => {
  const hostRoot = fs.mkdtempSync(path.join(os.tmpdir(), "clawx-clean-host-"));
  const hostInternalSentinel = path.join(hostRoot, "openclaw-internal.db");
  fs.writeFileSync(hostInternalSentinel, "openclaw-internal-sentinel-untouched", "utf8");

  const installDir = path.join(hostRoot, "plugins", "claw-nx-adapter");
  const dbPath = path.join(hostRoot, "data", "clawx-adapter.sqlite");
  fs.mkdirSync(path.dirname(dbPath), { recursive: true });

  try {
    const installRes = installPlugin({ targetDir: installDir });
    assert.equal(installRes.installedDir, installDir);
    const installedFiles = listFilesRecursive(installDir);
    assert.ok(installedFiles.length >= 8);
    for (const file of installedFiles) {
      assert.doesNotMatch(path.basename(file), /^\.env|secret|credential|keyring|\.sqlite|\.db$|\.key$|\.pem$/i);
    }

    const exampleKeyring = JSON.parse(fs.readFileSync(path.join(EXAMPLE_DIR, "keyring.example.json"), "utf8"));
    for (const entry of Object.values(exampleKeyring)) {
      assert.equal(entry.secret, "REPLACE_WITH_LOCAL_HMAC_SECRET");
    }

    const installedToolsMod = await import(pathToFileURL(path.join(installDir, "src/tools.mjs")).href);
    const installedAuthMod = await import(pathToFileURL(path.join(installDir, "src/auth.mjs")).href);
    const installedServerMod = await import(pathToFileURL(path.join(installDir, "src/server.mjs")).href);
    const installedStoreMod = await import(pathToFileURL(path.join(installDir, "src/store.mjs")).href);

    const localKeyring = structuredClone(exampleKeyring);
    localKeyring["qnx-orchestrator"].secret = "ephemeral-smoke-qnx";
    localKeyring["esp8266-office"].secret = "ephemeral-smoke-office";
    localKeyring["esp8266-kitchen"].secret = "ephemeral-smoke-kitchen";
    const keyringPath = path.join(hostRoot, "local.keyring.secrets.json");
    fs.writeFileSync(keyringPath, JSON.stringify(localKeyring), "utf8");

    const registeredTools = new Map();
    const { store } = installedToolsMod.register({
      config: { dbPath, keyringPath },
      registerTool: (tool) => registeredTools.set(tool.name, tool),
    });

    const manifestMsg = installedAuthMod.signMessage(JSON.parse(fs.readFileSync(path.join(EXAMPLE_DIR, "manifest.json"), "utf8")), localKeyring);
    const kitchenObs = installedAuthMod.signMessage(JSON.parse(fs.readFileSync(path.join(EXAMPLE_DIR, "obs_kitchen.json"), "utf8")), localKeyring);
    const officeObs = installedAuthMod.signMessage(
      {
        ...JSON.parse(fs.readFileSync(path.join(EXAMPLE_DIR, "obs_kitchen.json"), "utf8")),
        peer_id: "esp8266.office.1",
        device_id: "esp8266.office.1",
        entity_id: "room.office.dht11",
        boot_id: "office-boot-001",
        readings: { temp_c: 27.6, humidity_pct: 45 },
        auth: { scheme: "hmac-sha256", key_id: "esp8266-office", mac: "placeholder" },
      },
      localKeyring,
    );

    const srv1 = await listenLocal(installedServerMod.createAdapterServer({ store }));
    try {
      for (const page of ["overview", "storyboard", "codelab", "qnx-tech", "fault-matrix", "readiness"]) {
        const response = await fetch(`${srv1.base}/${page}.html`);
        assert.equal(response.status, 200, page);
        assert.match(await response.text(), /class="hub-nav"/);
      }
      for (const msg of [manifestMsg, officeObs, kitchenObs]) {
        assert.equal((await (await postJson(`${srv1.base}/ingest?now_mono_ms=16000`, msg)).json()).status, "accepted");
      }
      assert.equal((await (await postJson(`${srv1.base}/ingest?now_mono_ms=17000`, kitchenObs)).json()).reason, "duplicate_observation");
      assert.deepEqual(
        registeredTools.get("clawx_device_inventory").execute({ now_mono_ms: 17000 }).devices.map((d) => d.entity_id).sort(),
        ["room.kitchen.dht11", "room.office.dht11"],
      );
    } finally {
      await srv1.close();
      store.close();
    }

    const store2 = new installedStoreMod.AdapterStore({ dbPath, keyring: localKeyring });
    try {
      const stateAfterRestart = store2.getRoomState(18000);
      assert.equal(stateAfterRestart.indoor_sensors.length, 2);
      assert.equal(stateAfterRestart.indoor_sensors.find((s) => s.entity_id === "room.kitchen.dht11").readings.temp_c, 23.4);
    } finally {
      store2.close();
    }

    assert.equal(uninstallPlugin({ targetDir: installDir, dbPath }).removed, true);
    assert.equal(fs.existsSync(installDir), false);
    assert.equal(fs.existsSync(dbPath), false);
    assert.equal(fs.readFileSync(hostInternalSentinel, "utf8"), "openclaw-internal-sentinel-untouched");
  } finally {
    fs.rmSync(hostRoot, { recursive: true, force: true });
  }
});

test("missing, stale or Buoy-only data never proves the office rule input is nominal", () => {
  const buoy = { entity_id: "buoy.office", freshness: "fresh", readings: { temp_c: 22 } };
  const dht = { entity_id: "room.office.dht11", freshness: "unavailable" };
  for (const indoor_sensors of [[], [buoy], [dht], [buoy, dht]]) {
    const vm = buildViewModel({ connected: true, state: { indoor_sensors } });
    assert.equal(vm.mood, "unavailable");
    assert.match(vm.incident.stateLabel, /UNKNOWN/);
    assert.doesNotMatch(renderFlowchartSvg(vm), /NOMINAL|WATCHING SENSORS|SYNCED|IDLE \/\/ READY/);
    assert.doesNotMatch(renderSummaryRibbon(vm), /22°C|NORMAL/);
  }
  const vm = buildViewModel({ connected: false, state: { indoor_sensors: [buoy] } });
  assert.doesNotMatch(renderFlowchartSvg(vm) + renderSummaryRibbon(vm), /LOCAL OK|BUFFERING ON|QUEUED ON|NOMINAL|SYNCED/);
});

test("installer and uninstaller leave unrelated files alone", () => {
  const targetDir = fs.mkdtempSync(path.join(os.tmpdir(), "clawx-unrelated-"));
  try {
    const file = path.join(targetDir, "keep.txt");
    fs.writeFileSync(file, "preserve");
    for (const operation of [installPlugin, uninstallPlugin]) {
      assert.throws(() => operation({ targetDir }), /unrelated directory/);
      assert.equal(fs.readFileSync(file, "utf8"), "preserve");
    }
    fs.unlinkSync(file);
    installPlugin({ targetDir });
    installPlugin({ targetDir });
    assert.ok(fs.existsSync(path.join(targetDir, "hub-docs/codelab-qnx-slow-fetch-vs-rule.md")));
  } finally {
    fs.rmSync(targetDir, { recursive: true, force: true });
  }
});
