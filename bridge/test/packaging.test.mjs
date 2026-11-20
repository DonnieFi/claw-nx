import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { fileURLToPath, pathToFileURL } from "node:url";

import { installPlugin, uninstallPlugin } from "../scripts/install.mjs";

const HERE = path.dirname(fileURLToPath(import.meta.url));
const BRIDGE = path.resolve(HERE, "..");
const EXAMPLE_DIR = path.join(BRIDGE, "examples/second-device");

function listFilesRecursive(dir) {
  const out = [];
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) {
      out.push(...listFilesRecursive(full));
    } else {
      out.push(full);
    }
  }
  return out;
}

test("clean-host install, secrets exclusion, second-device extension, replay/outage, and clean uninstall", async () => {
  const hostRoot = fs.mkdtempSync(path.join(os.tmpdir(), "clawx-clean-host-"));
  const hostInternalSentinel = path.join(hostRoot, "openclaw-internal.db");
  fs.writeFileSync(hostInternalSentinel, "openclaw-internal-sentinel-untouched", "utf8");

  const installDir = path.join(hostRoot, "plugins", "claw-nx-adapter");
  const dbPath = path.join(hostRoot, "data", "clawx-adapter.sqlite");
  fs.mkdirSync(path.dirname(dbPath), { recursive: true });

  try {
    /* 1. Clean install + pinned versions + secrets exclusion audit. */
    const installRes = installPlugin({ targetDir: installDir });
    assert.equal(installRes.installedDir, installDir);

    const installedFiles = listFilesRecursive(installDir);
    assert.ok(installedFiles.length >= 8);
    for (const file of installedFiles) {
      const base = path.basename(file);
      assert.doesNotMatch(base, /^\.env|secret|credential|keyring|\.sqlite|\.db$|\.key$|\.pem$/i);
    }

    const pkg = JSON.parse(fs.readFileSync(path.join(installDir, "package.json"), "utf8"));
    const manifest = JSON.parse(fs.readFileSync(path.join(installDir, "openclaw.plugin.json"), "utf8"));
    assert.ok(pkg.engines.node);
    assert.ok(pkg.openclaw.supportedOpenClawVersion);
    assert.equal(manifest.id, "claw-nx-adapter");

    /* Verify tracked example keyring contains placeholders only, never real secrets. */
    const exampleKeyring = JSON.parse(fs.readFileSync(path.join(EXAMPLE_DIR, "keyring.example.json"), "utf8"));
    for (const entry of Object.values(exampleKeyring)) {
      assert.equal(entry.secret, "REPLACE_WITH_LOCAL_HMAC_SECRET");
    }

    /* 2. Dynamically load the INSTALLED copy via public plugin interface. */
    const installedToolsMod = await import(pathToFileURL(path.join(installDir, "src/tools.mjs")).href);
    const installedAuthMod = await import(pathToFileURL(path.join(installDir, "src/auth.mjs")).href);
    const installedServerMod = await import(pathToFileURL(path.join(installDir, "src/server.mjs")).href);
    const installedStoreMod = await import(pathToFileURL(path.join(installDir, "src/store.mjs")).href);

    /* Construct an ephemeral local keyring in tmpDir (never inside installDir or repo). */
    const localKeyring = structuredClone(exampleKeyring);
    localKeyring["qnx-orchestrator"].secret = "ephemeral-smoke-qnx";
    localKeyring["esp8266-office"].secret = "ephemeral-smoke-office";
    localKeyring["esp8266-kitchen"].secret = "ephemeral-smoke-kitchen";
    const keyringPath = path.join(hostRoot, "local.keyring.secrets.json");
    fs.writeFileSync(keyringPath, JSON.stringify(localKeyring), "utf8");

    const registeredTools = new Map();
    const { store } = installedToolsMod.register({
      config: { dbPath, keyringPath },
      registerTool(tool) {
        registeredTools.set(tool.name, tool);
      },
    });

    assert.deepEqual(
      [...registeredTools.keys()].sort(),
      ["clawx_device_inventory", "clawx_event_history", "clawx_explain_room", "clawx_room_state"]
    );

    /* 3. Onboard second fixture device (room.kitchen.dht11) via documented contract only. */
    const manifestMsg = installedAuthMod.signMessage(
      JSON.parse(fs.readFileSync(path.join(EXAMPLE_DIR, "manifest.json"), "utf8")),
      localKeyring
    );
    const kitchenObs = installedAuthMod.signMessage(
      JSON.parse(fs.readFileSync(path.join(EXAMPLE_DIR, "obs_kitchen.json"), "utf8")),
      localKeyring
    );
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
      localKeyring
    );

    const srv1 = installedServerMod.createAdapterServer({ store });
    await new Promise((r) => srv1.listen(0, "127.0.0.1", r));
    const base1 = `http://127.0.0.1:${srv1.address().port}`;

    try {
      for (const msg of [manifestMsg, officeObs, kitchenObs]) {
        const res = await fetch(`${base1}/ingest?now_mono_ms=16000`, {
          method: "POST",
          headers: { "content-type": "application/json" },
          body: JSON.stringify(msg),
        });
        assert.equal(res.status, 200);
        assert.equal((await res.json()).status, "accepted");
      }

      /* Replay check on installed copy: duplicate observation ignored cleanly. */
      const dupRes = await fetch(`${base1}/ingest?now_mono_ms=17000`, {
        method: "POST",
        headers: { "content-type": "application/json" },
        body: JSON.stringify(kitchenObs),
      });
      assert.equal((await dupRes.json()).reason, "duplicate_observation");

      const inv = registeredTools.get("clawx_device_inventory").execute({ now_mono_ms: 17000 });
      const ids = inv.devices.map((d) => d.entity_id).sort();
      assert.deepEqual(ids, ["room.kitchen.dht11", "room.office.dht11"]);
    } finally {
      await new Promise((r) => srv1.close(r));
      store.close();
    }

    /* 4. Outage check + restart recovery on persisted plugin-owned SQLite DB. */
    await assert.rejects(fetch(`${base1}/health`, { signal: AbortSignal.timeout(1000) }));

    const store2 = new installedStoreMod.AdapterStore({ dbPath, keyring: localKeyring });
    try {
      const stateAfterRestart = store2.getRoomState(18000);
      assert.equal(stateAfterRestart.indoor_sensors.length, 2);
      const kitchen = stateAfterRestart.indoor_sensors.find((s) => s.entity_id === "room.kitchen.dht11");
      assert.equal(kitchen.readings.temp_c, 23.4);
    } finally {
      store2.close();
    }

    /* 5. Clean uninstall leaves OpenClaw host internal DB untouched. */
    const unRes = uninstallPlugin({ targetDir: installDir, dbPath });
    assert.equal(unRes.removed, true);
    assert.equal(fs.existsSync(installDir), false);
    assert.equal(fs.existsSync(dbPath), false);
    assert.equal(fs.readFileSync(hostInternalSentinel, "utf8"), "openclaw-internal-sentinel-untouched");
  } finally {
    fs.rmSync(hostRoot, { recursive: true, force: true });
  }
});
