import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";

import { expandHome, signMessage, verifyMessage } from "../src/auth.mjs";
import { createAdapterServer } from "../src/server.mjs";
import { AdapterStore } from "../src/store.mjs";
import pluginDefault, { register, resolveOpenClawSendDurableMessageBatch } from "../src/tools.mjs";
import { KEYRING, REPO, VALID_DIR, listenLocal, loadFixture, postJson } from "./_helpers.mjs";

test("cross-language HMAC-SHA256 verification passes on all 10 protocol/v1 fixtures and rejects spoofing", () => {
  const files = fs.readdirSync(VALID_DIR).filter((f) => f.endsWith(".json")).sort();
  assert.equal(files.length, 10);
  for (const file of files) {
    const res = verifyMessage(loadFixture(file), KEYRING);
    assert.equal(res.ok, true, `${file} failed verification: ${res.reason}`);
  }

  const spoof = loadFixture("obs_esp8266_room.json");
  spoof.entity_id = "outdoor.halifax.downtown";
  assert.equal(verifyMessage(signMessage(spoof, KEYRING), KEYRING).reason, "unauthorized_peer:entity_not_permitted");
});

test("store handles wall-clock freshness, dedupe, out-of-order acks, outdoor unknown/weather, expired cmds, and clear_alert", () => {
  let fakeWall = Date.parse("2026-11-19T21:00:26Z");
  const liveStore = new AdapterStore({ keyring: KEYRING, wallNowMs: () => fakeWall });
  try {
    assert.equal(liveStore.ingest(loadFixture("obs_esp8266_room.json")).freshness, "fresh");
    assert.equal(liveStore.ingest(loadFixture("cmd_buoy_warning1.json")).status, "accepted");
    fakeWall += 2000;
    const st = liveStore.getRoomState();
    assert.equal(st.indoor_sensors[0].freshness, "fresh");
    assert.ok(st.active_incident.ack_remaining_ms > 10000);
    fakeWall += 31000;
    assert.equal(liveStore.getRoomState().indoor_sensors[0].freshness, "unavailable");
  } finally {
    liveStore.close();
  }

  const store = new AdapterStore({ keyring: KEYRING });
  try {
    assert.equal(store.ingest(loadFixture("capability_manifest.json"), 1000).status, "accepted");
    assert.equal(store.ingest(loadFixture("obs_esp8266_room.json"), 10050).status, "accepted");
    assert.equal(store.ingest(loadFixture("obs_buoy_room.json"), 11020).status, "accepted");
    assert.equal(store.getRoomState(15000).outdoor_context.status, "missing");
    assert.equal(store.getRoomState(15000).outdoor_context.counts_as_cooling, false);
    assert.equal(store.getRoomState(15000).heat_classification, "none");

    assert.equal(store.ingest(loadFixture("obs_outdoor_fresh.json"), 12050).status, "accepted");
    assert.equal(store.ingest(loadFixture("ack_buoy_touch.json"), 24990).status, "accepted");
    assert.equal(store.ingest(loadFixture("cmd_buoy_warning1.json"), 25005).status, "accepted");
    assert.equal(store.ingest(loadFixture("receipt_buoy_applied.json"), 25045).status, "accepted");

    const countBefore = store.getEventHistory({ limit: 100 }).length;
    assert.equal(store.ingest(loadFixture("obs_esp8266_room.json"), 32000).reason, "duplicate_observation");
    assert.equal(store.ingest(loadFixture("cmd_buoy_warning1.json"), 32000).reason, "duplicate_command");
    assert.equal(store.ingest(loadFixture("receipt_buoy_applied.json"), 32000).reason, "duplicate_receipt");
    assert.equal(store.ingest(loadFixture("ack_buoy_touch.json"), 32000).reason, "duplicate_ack");
    assert.equal(store.getEventHistory({ limit: 100 }).length, countBefore);

    const state = store.getRoomState(32000);
    assert.equal(state.heat_classification, "room_incident");
    assert.equal(state.outdoor_context.status, "fresh");
    assert.equal(state.outdoor_context.readings.temp_c, 11.2);
    assert.equal(state.active_incident.acked, true);
    assert.ok(state.response_status.local_receipt);
    assert.equal(store.getRoomState(612001).outdoor_context.status, "stale");
    assert.equal(store.getRoomState(612001).outdoor_context.counts_as_cooling, false);

    const expiredCmd = loadFixture("cmd_buoy_warning1.json");
    expiredCmd.revision = 5;
    expiredCmd.idempotency_key = "ev1-rev5-expired";
    expiredCmd.params.level = "warning_2";
    assert.equal(store.ingest(signMessage(expiredCmd, KEYRING), 99999).status, "recorded_expired");
    assert.equal(store.getRoomState(33000).active_incident.state, "warning_1");

    const clearCmd = loadFixture("cmd_buoy_warning1.json");
    clearCmd.revision = 3;
    clearCmd.action = "clear_alert";
    clearCmd.idempotency_key = "ev1-rev3-clear";
    clearCmd.issued_mono_ms = 34000;
    clearCmd.expires_mono_ms = 50000;
    assert.equal(store.ingest(signMessage(clearCmd, KEYRING), 35000).status, "accepted");
    assert.equal(store.getRoomState(36000).active_incident, null);
    assert.equal(store.getRoomState(36000).heat_classification, "none");
  } finally {
    store.close();
  }
});

test("HTTP validation, adapter outage, SQLite restart, and snapshot reconciliation", async () => {
  const unauthStore = new AdapterStore({ keyring: null });
  const unauthSrv = await listenLocal(createAdapterServer({ store: unauthStore }));
  try {
    assert.equal((await fetch(`${unauthSrv.base}/api/state?now_mono_ms=abc`)).status, 400);
    assert.equal((await postJson(`${unauthSrv.base}/api/tools/clawx_room_state`, null)).status, 400);
    const bad = await postJson(`${unauthSrv.base}/ingest`, {
      schema_version: "1.0.0",
      kind: "sensor_observation",
      peer_id: "x",
      sent_mono_ms: 1,
      sent_utc: "2026-11-19T21:00:00Z",
    });
    assert.equal(bad.status, 400);
  } finally {
    await unauthSrv.close();
    unauthStore.close();
  }

  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "clawx-bridge-"));
  const dbPath = path.join(tmpDir, "adapter.sqlite");
  const store1 = new AdapterStore({ dbPath, keyring: KEYRING });
  const srv1 = await listenLocal(createAdapterServer({ store: store1 }));
  try {
    assert.equal((await postJson(`${srv1.base}/ingest?now_mono_ms=10050`, loadFixture("obs_esp8266_room.json"))).status, 200);
  } finally {
    await srv1.close();
    store1.close();
  }

  await assert.rejects(fetch(`${srv1.base}/health`, { signal: AbortSignal.timeout(1000) }));

  const store2 = new AdapterStore({ dbPath, keyring: KEYRING });
  const srv2 = await listenLocal(createAdapterServer({ store: store2 }));
  try {
    const snap = loadFixture("snapshot_reconnect.json");
    const body1 = await (await postJson(`${srv2.base}/ingest?now_mono_ms=50000`, snap)).json();
    assert.equal(body1.status, "reconciled");
    assert.equal(body1.suppress_obsolete_urgent, true);
    assert.equal(body1.outbox_watermark, 7);

    const body2 = await (await postJson(`${srv2.base}/ingest?now_mono_ms=51000`, snap)).json();
    assert.equal(body2.reason, "duplicate_or_older_snapshot");

    const explain = await (await fetch(`${srv2.base}/api/explain?now_mono_ms=50000`)).json();
    assert.equal(explain.grounded, true);
    assert.equal(explain.state.active_incident.state, "warning_1");
    assert.equal(explain.state.active_incident.acked, true);
    assert.ok(explain.state.indoor_sensors.some((s) => s.entity_id === "buoy.office"));
    assert.equal((await (await fetch(`${srv2.base}/api/state?now_mono_ms=700000`)).json()).outdoor_context.status, "stale");

    const clearSnap = loadFixture("snapshot_reconnect.json");
    clearSnap.snapshot_seq = 5;
    clearSnap.outdoor_context.status = "stale";
    clearSnap.captured_mono_ms = 60000;
    clearSnap.active_incident = { event_id: 0, revision: 1, state: "normal", classification: "none", acked: false };
    await postJson(`${srv2.base}/ingest?now_mono_ms=60000`, signMessage(clearSnap, KEYRING));
    const cleared = await (await fetch(`${srv2.base}/api/state?now_mono_ms=60000`)).json();
    assert.equal(cleared.active_incident, null);
    assert.equal(cleared.heat_classification, "none");
    const snapshots = store2.getEventHistory({ kind: "state_snapshot" });
    assert.match(snapshots.at(-2).summary, /warning_1, acked=true, outdoor at capture=fresh 11\.2 °C/);
    assert.match(snapshots.at(-1).summary, /normal, outdoor at capture=stale$/);
  } finally {
    await srv2.close();
    store2.close();
    fs.rmSync(tmpDir, { recursive: true, force: true });
  }
});

test("OpenClaw plugin lifecycle (direct, discovery, full registerService, AgentToolResult, and durable sender resolution)", async () => {
  const manifest = JSON.parse(fs.readFileSync(path.join(REPO, "bridge/openclaw.plugin.json"), "utf8"));
  assert.equal(manifest.id, "claw-nx-adapter");
  assert.equal(pluginDefault.id, "claw-nx-adapter");
  assert.equal(expandHome("~/test.db"), path.join(os.homedir(), "test.db"));

  /* 1. Discovery mode registers tools without binding ports or registering services. */
  const discTools = [];
  let discServices = 0;
  register({
    registrationMode: "tool-discovery",
    pluginConfig: { dbPath: ":memory:", listenPort: 0 },
    registerTool: (t) => discTools.push(t),
    registerService: () => {
      discServices += 1;
    },
  });
  assert.equal(discTools.length, 4);
  assert.equal(discServices, 0);

  /* 2. Full Gateway mode uses api.pluginConfig, registerService, and AgentToolResult with cross-clock age. */
  const fullTools = new Map();
  let registeredService = null;
  let nowWall = 1_795_391_538_122;
  const gwStore = new AdapterStore({ dbPath: ":memory:", keyring: KEYRING, wallNowMs: () => nowWall });
  register({
    registrationMode: "full",
    config: { gateway: { port: 18789 } },
    pluginConfig: { store: gwStore, listenHost: "127.0.0.1", listenPort: 0 },
    registerTool: (t) => fullTools.set(t.name, t),
    registerService: (svc) => {
      registeredService = svc;
    },
  });
  assert.ok(registeredService);
  await registeredService.start({ config: { gateway: { port: 18789 } } });
  try {
    const obs = signMessage(
      {
        schema_version: "1.0.0",
        kind: "sensor_observation",
        peer_id: "esp8266.office.1",
        sent_mono_ms: 20994090,
        sent_utc: "1970-01-01T05:49:54Z",
        device_id: "esp8266.office.1",
        entity_id: "room.office.dht11",
        location_scope: "indoor",
        locality: "local_lan",
        boot_id: "esp-51c717-a2ca4c7f",
        seq: 4163,
        observed_mono_ms: 20994090,
        observed_utc: "1970-01-01T05:49:54Z",
        freshness_ttl_ms: 30000,
        quality: "ok",
        readings: { temp_c: 23.0, humidity_pct: 50.0 },
        units: { temp_c: "degC", humidity_pct: "%RH" },
        auth: { scheme: "hmac-sha256", key_id: "test-esp8266-office" },
      },
      KEYRING,
    );
    assert.equal(gwStore.ingest(obs).status, "accepted");
    nowWall += 4785;
    const agentRes = fullTools.get("clawx_room_state").execute("call-1", {});
    const parsed = JSON.parse(agentRes.content[0].text);
    assert.equal(parsed.indoor_sensors[0].age_ms, 4785);
    assert.equal(parsed.indoor_sensors[0].age_seconds, 4.8);
    assert.equal(parsed.indoor_sensors[0].freshness, "fresh");
    assert.ok(fullTools.get("clawx_room_state").execute(null));
  } finally {
    await registeredService.stop();
  }

  /* 3. Hermetic anchor resolution for resolveOpenClawSendDurableMessageBatch + fail-closed missing check. */
  const fakeRoot = fs.mkdtempSync(path.join(os.tmpdir(), "clawx-oc-anchor-"));
  try {
    const pkgDir = path.join(fakeRoot, "node_modules/openclaw");
    fs.mkdirSync(path.join(pkgDir, "plugin-sdk"), { recursive: true });
    fs.writeFileSync(
      path.join(pkgDir, "package.json"),
      JSON.stringify({ name: "openclaw", type: "module", exports: { "./plugin-sdk/channel-outbound": "./plugin-sdk/channel-outbound.mjs" } }),
    );
    fs.writeFileSync(
      path.join(pkgDir, "plugin-sdk/channel-outbound.mjs"),
      "export async function sendDurableMessageBatch() { return { status: 'sent' }; }\n",
    );
    const anchorBin = path.join(fakeRoot, "openclaw.mjs");
    fs.writeFileSync(anchorBin, "// anchor\n");

    const resolvedFn = await resolveOpenClawSendDurableMessageBatch([anchorBin]);
    assert.equal(typeof resolvedFn, "function");
    assert.equal(await resolveOpenClawSendDurableMessageBatch(["/nonexistent/openclaw.mjs"]), null);
  } finally {
    fs.rmSync(fakeRoot, { recursive: true, force: true });
  }
});

test("limited history and explanations keep the latest ingest window in order", () => {
  const store = new AdapterStore({ keyring: KEYRING });
  try {
    store.ingest(loadFixture("obs_esp8266_room.json"), 10050);
    store.ingest(loadFixture("obs_outdoor_fresh.json"), 12050);
    store.ingest(loadFixture("cmd_buoy_warning1.json"), 25005);
    const events = store.getEventHistory();
    assert.ok(events.length >= 3);
    assert.deepEqual(store.explainRoom(30000, 2).timeline, events.slice(-2));
    assert.deepEqual(store.getEventHistory({ kind: "sensor_observation", limit: 1 }), events.slice(1, 2));
  } finally {
    store.close();
  }
});
