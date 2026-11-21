import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";

import { expandHome, loadKeyring, signMessage, verifyMessage } from "../src/auth.mjs";
import { createAdapterServer } from "../src/server.mjs";
import { AdapterStore } from "../src/store.mjs";
import { register } from "../src/tools.mjs";

const HERE = path.dirname(fileURLToPath(import.meta.url));
const REPO = path.resolve(HERE, "../..");
const VALID_DIR = path.join(REPO, "protocol/v1/fixtures/valid");
const KEYRING = loadKeyring(path.join(REPO, "protocol/v1/fixtures/test_keyring.json"));

function loadFixture(name) {
  return JSON.parse(fs.readFileSync(path.join(VALID_DIR, name), "utf8"));
}

test("cross-language HMAC-SHA256 verification passes on all 10 protocol/v1 fixtures and non-ASCII UTF-8", () => {
  const files = fs.readdirSync(VALID_DIR).filter((f) => f.endsWith(".json")).sort();
  assert.equal(files.length, 10);
  for (const file of files) {
    const msg = loadFixture(file);
    const res = verifyMessage(msg, KEYRING);
    assert.equal(res.ok, true, `${file} failed verification: ${res.reason}`);
  }

  /* Cross-entity spoofing rejected by allowed_entities binding. */
  const spoof = loadFixture("obs_esp8266_room.json");
  spoof.entity_id = "outdoor.halifax.robieandnorth";
  const signedSpoof = signMessage(spoof, KEYRING);
  assert.equal(verifyMessage(signedSpoof, KEYRING).reason, "unauthorized_peer:entity_not_permitted");
});

test("live wall-clock defaults avoid QNX monotonic epoch mismatch (Finding #1)", () => {
  let fakeWall = Date.parse("2026-11-19T21:00:26Z");
  const store = new AdapterStore({ keyring: KEYRING, wallNowMs: () => fakeWall });
  try {
    /* Ingest with NO virtual now_mono_ms (real production path). */
    const obsRes = store.ingest(loadFixture("obs_esp8266_room.json"));
    assert.equal(obsRes.status, "accepted");
    assert.equal(obsRes.freshness, "fresh");

    const cmdRes = store.ingest(loadFixture("cmd_buoy_warning1.json"));
    assert.equal(cmdRes.status, "accepted");

    /* 2 seconds later on host clock -> still fresh & ~13s remaining on countdown. */
    fakeWall += 2000;
    const state = store.getRoomState();
    assert.equal(state.indoor_sensors[0].freshness, "fresh");
    assert.ok(state.active_incident.ack_remaining_ms > 10000);

    /* 31 seconds later -> observation transitions to unavailable cleanly. */
    fakeWall += 31000;
    assert.equal(store.getRoomState().indoor_sensors[0].freshness, "unavailable");
  } finally {
    store.close();
  }
});

test("ingests manifest, observations, alerts, acks with replay dedupe, clear_alert, and out-of-order ack", () => {
  const store = new AdapterStore({ keyring: KEYRING });
  try {
    assert.equal(store.ingest(loadFixture("capability_manifest.json"), 1000).status, "accepted");
    assert.equal(store.ingest(loadFixture("obs_esp8266_room.json"), 10050).status, "accepted");
    assert.equal(store.ingest(loadFixture("obs_buoy_room.json"), 11020).status, "accepted");
    assert.equal(store.ingest(loadFixture("obs_outdoor_fresh.json"), 12050).status, "accepted");

    /* No active incident -> adapter must NOT invent room_incident (Finding #2). */
    assert.equal(store.getRoomState(15000).heat_classification, "none");
    assert.equal(store.getRoomState(15000).active_incident, null);

    /* Out-of-order ack arriving BEFORE display_alert is preserved (Finding #10). */
    assert.equal(store.ingest(loadFixture("ack_buoy_touch.json"), 24990).status, "accepted");
    assert.equal(store.ingest(loadFixture("cmd_buoy_warning1.json"), 25005).status, "accepted");
    assert.equal(store.ingest(loadFixture("receipt_buoy_applied.json"), 25045).status, "accepted");

    const countBeforeReplay = store.getEventHistory({ limit: 100 }).length;
    assert.equal(store.ingest(loadFixture("obs_esp8266_room.json"), 32000).reason, "duplicate_observation");
    assert.equal(store.ingest(loadFixture("cmd_buoy_warning1.json"), 32000).reason, "duplicate_command");
    assert.equal(store.ingest(loadFixture("receipt_buoy_applied.json"), 32000).reason, "duplicate_receipt");
    assert.equal(store.ingest(loadFixture("ack_buoy_touch.json"), 32000).reason, "duplicate_ack");
    assert.equal(store.getEventHistory({ limit: 100 }).length, countBeforeReplay);

    const state = store.getRoomState(32000);
    assert.equal(state.heat_classification, "room_incident");
    assert.equal(state.outdoor_context.status, "fresh");
    assert.equal(state.outdoor_context.readings.temp_c, 11.2);
    assert.equal(state.active_incident.event_id, 1);
    assert.equal(state.active_incident.acked, true);
    assert.ok(state.response_status.local_receipt);

    /* Expired urgent command does NOT mutate incidents (Finding #7). */
    const expiredCmd = loadFixture("cmd_buoy_warning1.json");
    expiredCmd.revision = 5;
    expiredCmd.idempotency_key = "ev1-rev5-expired";
    expiredCmd.params.level = "warning_2";
    const expRes = store.ingest(signMessage(expiredCmd, KEYRING), 99999);
    assert.equal(expRes.status, "recorded_expired");
    assert.equal(store.getRoomState(33000).active_incident.state, "warning_1");

    /* clear_alert removes incident from active_incident (Finding #2). */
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

test("outdoor freshness handles fresh, stale, and missing as unknown (never cooling)", () => {
  const sMissing = new AdapterStore({ keyring: KEYRING });
  try {
    sMissing.ingest(loadFixture("obs_esp8266_room.json"), 10050);
    const st = sMissing.getRoomState(15000);
    assert.equal(st.outdoor_context.status, "missing");
    assert.equal(st.outdoor_context.counts_as_cooling, false);
    assert.equal(st.heat_classification, "none");
  } finally {
    sMissing.close();
  }

  const sHot = new AdapterStore({ keyring: KEYRING });
  try {
    sHot.ingest(loadFixture("obs_esp8266_room.json"), 10050);
    const hotOutdoor = loadFixture("obs_outdoor_fresh.json");
    hotOutdoor.readings.temp_c = 26.5;
    sHot.ingest(signMessage(hotOutdoor, KEYRING), 12050);

    const weatherAlert = loadFixture("cmd_buoy_warning1.json");
    weatherAlert.params.classification = "weather";
    weatherAlert.idempotency_key = "ev1-weather-test";
    sHot.ingest(signMessage(weatherAlert, KEYRING), 25005);

    const stFresh = sHot.getRoomState(26000);
    assert.equal(stFresh.outdoor_context.status, "fresh");
    assert.equal(stFresh.heat_classification, "weather");

    const stStale = sHot.getRoomState(612001);
    assert.equal(stStale.outdoor_context.status, "stale");
    assert.equal(stStale.outdoor_context.counts_as_cooling, false);
  } finally {
    sHot.close();
  }
});

test("HTTP validation rejects invalid now_mono_ms, malformed payloads, and null tool params (Findings #6, #11)", async () => {
  const store = new AdapterStore({ keyring: null });
  const srv = createAdapterServer({ store });
  await new Promise((r) => srv.listen(0, "127.0.0.1", r));
  const base = `http://127.0.0.1:${srv.address().port}`;

  try {
    const badNow = await fetch(`${base}/api/state?now_mono_ms=abc`);
    assert.equal(badNow.status, 400);

    const badTool = await fetch(`${base}/api/tools/clawx_room_state`, {
      method: "POST",
      headers: { "content-type": "application/json" },
      body: "null",
    });
    assert.equal(badTool.status, 400);

    /* Malformed observation with keyring=null must return 400, never 500 SQLite crash. */
    const badIngest = await fetch(`${base}/ingest`, {
      method: "POST",
      headers: { "content-type": "application/json" },
      body: JSON.stringify({ schema_version: "1.0.0", kind: "sensor_observation", peer_id: "x", sent_mono_ms: 1, sent_utc: "2026-11-19T21:00:00Z" }),
    });
    assert.equal(badIngest.status, 400);
  } finally {
    await new Promise((r) => srv.close(r));
    store.close();
  }
});

test("adapter outage, SQLite persistence restart, snapshot devices/recovery reconciliation, and bounded events", async () => {
  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "clawx-bridge-"));
  const dbPath = path.join(tmpDir, "adapter.sqlite");

  const store1 = new AdapterStore({ dbPath, keyring: KEYRING });
  const srv1 = createAdapterServer({ store: store1 });
  await new Promise((r) => srv1.listen(0, "127.0.0.1", r));
  const { port } = srv1.address();
  const base = `http://127.0.0.1:${port}`;

  try {
    const r1 = await fetch(`${base}/ingest?now_mono_ms=10050`, {
      method: "POST",
      headers: { "content-type": "application/json" },
      body: JSON.stringify(loadFixture("obs_esp8266_room.json")),
    });
    assert.equal(r1.status, 200);
  } finally {
    await new Promise((r) => srv1.close(r));
    store1.close();
  }

  await assert.rejects(fetch(`${base}/health`, { signal: AbortSignal.timeout(1000) }));

  const store2 = new AdapterStore({ dbPath, keyring: KEYRING });
  const srv2 = createAdapterServer({ store: store2 });
  await new Promise((r) => srv2.listen(0, "127.0.0.1", r));
  const base2 = `http://127.0.0.1:${srv2.address().port}`;

  try {
    const snap = loadFixture("snapshot_reconnect.json");
    const rSnap1 = await fetch(`${base2}/ingest?now_mono_ms=50000`, {
      method: "POST",
      headers: { "content-type": "application/json" },
      body: JSON.stringify(snap),
    });
    const body1 = await rSnap1.json();
    assert.equal(body1.status, "reconciled");
    assert.equal(body1.suppress_obsolete_urgent, true);
    assert.equal(body1.outbox_watermark, 7);

    const rSnap2 = await fetch(`${base2}/ingest?now_mono_ms=51000`, {
      method: "POST",
      headers: { "content-type": "application/json" },
      body: JSON.stringify(snap),
    });
    assert.equal((await rSnap2.json()).reason, "duplicate_or_older_snapshot");

    const explain = await (await fetch(`${base2}/api/explain?now_mono_ms=50000`)).json();
    assert.equal(explain.grounded, true);
    assert.equal(explain.state.active_incident.state, "warning_1");
    assert.equal(explain.state.active_incident.acked, true);
    assert.equal(explain.state.active_incident.classification, "room_incident");
    assert.equal(explain.state.reconcile.outbox_watermark, 7);
    /* Snapshot devices reconciled (buoy.office from snapshot + room.office.dht11 from DB). */
    assert.ok(explain.state.indoor_sensors.some((s) => s.entity_id === "buoy.office"));
    /* Snapshot outdoor context expires to stale past TTL. */
    const staleSnapState = await (await fetch(`${base2}/api/state?now_mono_ms=700000`)).json();
    assert.equal(staleSnapState.outdoor_context.status, "stale");

    /* Recovery snapshot clears active incident cleanly. */
    const clearSnap = loadFixture("snapshot_reconnect.json");
    clearSnap.snapshot_seq = 5;
    clearSnap.captured_mono_ms = 60000;
    clearSnap.active_incident = { event_id: 0, revision: 1, state: "normal", classification: "none", acked: false };
    await fetch(`${base2}/ingest?now_mono_ms=60000`, {
      method: "POST",
      headers: { "content-type": "application/json" },
      body: JSON.stringify(signMessage(clearSnap, KEYRING)),
    });
    const cleared = await (await fetch(`${base2}/api/state?now_mono_ms=60000`)).json();
    assert.equal(cleared.active_incident, null);
    assert.equal(cleared.heat_classification, "none");
  } finally {
    await new Promise((r) => srv2.close(r));
    store2.close();
    fs.rmSync(tmpDir, { recursive: true, force: true });
  }
});

test("OpenClaw plugin register(api) exposes tools, expands ~/, handles null params, and starts HTTP server", async () => {
  const manifest = JSON.parse(fs.readFileSync(path.join(REPO, "bridge/openclaw.plugin.json"), "utf8"));
  assert.equal(manifest.id, "claw-nx-adapter");
  assert.equal(expandHome("~/test.db"), path.join(os.homedir(), "test.db"));

  const registered = new Map();
  const mockApi = {
    config: { dbPath: ":memory:", keyring: KEYRING, listenHost: "127.0.0.1", listenPort: 0 },
    registerTool(tool) {
      registered.set(tool.name, tool);
    },
  };

  const { store, server, stop } = register(mockApi);
  try {
    assert.ok(server);
    await new Promise((r) => (server.listening ? r() : server.once("listening", r)));
    const health = await fetch(`http://127.0.0.1:${server.address().port}/health`);
    assert.equal(health.status, 200);

    assert.deepEqual(
      [...registered.keys()].sort(),
      ["clawx_device_inventory", "clawx_event_history", "clawx_explain_room", "clawx_room_state"]
    );
    /* Null params must not throw TypeError. */
    assert.ok(registered.get("clawx_room_state").execute(null));

    store.ingest(loadFixture("capability_manifest.json"), 1000);
    store.ingest(loadFixture("obs_esp8266_room.json"), 10050);
    store.ingest(loadFixture("obs_outdoor_fresh.json"), 12050);
    store.ingest(loadFixture("cmd_buoy_warning1.json"), 25005);
    store.ingest(loadFixture("ack_buoy_touch.json"), 31010);

    const inv = registered.get("clawx_device_inventory").execute({ now_mono_ms: 32000 });
    assert.equal(inv.devices.length, 5);

    const answer = registered.get("clawx_explain_room").execute({ now_mono_ms: 32000 });
    assert.equal(answer.grounded, true);
    assert.equal(answer.state.heat_classification, "room_incident");
    assert.equal(answer.state.outdoor_context.readings.temp_c, 11.2);
    assert.ok(answer.timeline.some((e) => e.kind === "ack_event"));
  } finally {
    await stop();
  }
});
