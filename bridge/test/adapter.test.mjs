import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";

import { loadKeyring, signMessage, verifyMessage } from "../src/auth.mjs";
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

test("cross-language HMAC-SHA256 verification passes on all 10 protocol/v1 fixtures", () => {
  const files = fs.readdirSync(VALID_DIR).filter((f) => f.endsWith(".json")).sort();
  assert.equal(files.length, 10);
  for (const file of files) {
    const msg = loadFixture(file);
    const res = verifyMessage(msg, KEYRING);
    assert.equal(res.ok, true, `${file} failed verification: ${res.reason}`);
  }
});

test("ingests manifest, room/outdoor observations, alerts, acks with replay deduplication", () => {
  const store = new AdapterStore({ keyring: KEYRING });
  try {
    assert.equal(store.ingest(loadFixture("capability_manifest.json"), 1000).status, "accepted");
    assert.equal(store.ingest(loadFixture("obs_esp8266_room.json"), 10050).status, "accepted");
    assert.equal(store.ingest(loadFixture("obs_buoy_room.json"), 11020).status, "accepted");
    assert.equal(store.ingest(loadFixture("obs_outdoor_fresh.json"), 12050).status, "accepted");
    assert.equal(store.ingest(loadFixture("cmd_buoy_warning1.json"), 25005).status, "accepted");
    assert.equal(store.ingest(loadFixture("receipt_buoy_applied.json"), 25045).status, "accepted");
    assert.equal(store.ingest(loadFixture("ack_buoy_touch.json"), 31010).status, "accepted");

    const countBeforeReplay = store.getEventHistory({ limit: 100 }).length;

    /* Replay exact same observations, command, receipt, and ack: zero duplicates created. */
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
  } finally {
    store.close();
  }
});

test("outdoor classification handles weather, stale, and missing as unknown (never cooling)", () => {
  /* Missing outdoor -> unknown, counts_as_cooling: false. */
  const sMissing = new AdapterStore({ keyring: KEYRING });
  try {
    sMissing.ingest(loadFixture("obs_esp8266_room.json"), 10050);
    const st = sMissing.getRoomState(15000);
    assert.equal(st.outdoor_context.status, "missing");
    assert.equal(st.outdoor_context.counts_as_cooling, false);
    assert.equal(st.heat_classification, "unknown");
  } finally {
    sMissing.close();
  }

  /* Hot outdoor (26.5 C vs indoor 27.4 C) -> weather; later stale -> unknown. */
  const sHot = new AdapterStore({ keyring: KEYRING });
  try {
    sHot.ingest(loadFixture("obs_esp8266_room.json"), 10050);
    const hotOutdoor = loadFixture("obs_outdoor_fresh.json");
    hotOutdoor.readings.temp_c = 26.5;
    sHot.ingest(signMessage(hotOutdoor, KEYRING), 12050);

    const stFresh = sHot.getRoomState(15000);
    assert.equal(stFresh.outdoor_context.status, "fresh");
    assert.equal(stFresh.heat_classification, "weather");

    const stStale = sHot.getRoomState(612001);
    assert.equal(stStale.outdoor_context.status, "stale");
    assert.equal(stStale.outdoor_context.counts_as_cooling, false);
    assert.equal(stStale.heat_classification, "unknown");
  } finally {
    sHot.close();
  }
});

test("adapter outage, SQLite persistence restart, and snapshot reconciliation without duplicate alerts", async () => {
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

  /* Simulate adapter outage: upstream call fails fast without blocking QNX. */
  await assert.rejects(
    fetch(`${base}/health`, { signal: AbortSignal.timeout(1000) })
  );

  /* Restart adapter on the same plugin-owned SQLite DB and reconcile authoritative snapshot. */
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

    /* Duplicate snapshot replay ignored. */
    const rSnap2 = await fetch(`${base2}/ingest?now_mono_ms=51000`, {
      method: "POST",
      headers: { "content-type": "application/json" },
      body: JSON.stringify(snap),
    });
    assert.equal((await rSnap2.json()).reason, "duplicate_or_older_snapshot");

    const explain = await (await fetch(`${base2}/api/explain?now_mono_ms=50000`)).json();
    assert.equal(explain.grounded, true);
    assert.equal(explain.state.active_incident.state, "warning_1_acked");
    assert.equal(explain.state.active_incident.classification, "room_incident");
    assert.equal(explain.state.reconcile.outbox_watermark, 7);
  } finally {
    await new Promise((r) => srv2.close(r));
    store2.close();
    fs.rmSync(tmpDir, { recursive: true, force: true });
  }
});

test("OpenClaw plugin register(api) exposes all 4 grounded query tools", () => {
  const manifest = JSON.parse(fs.readFileSync(path.join(REPO, "bridge/openclaw.plugin.json"), "utf8"));
  assert.equal(manifest.id, "claw-nx-adapter");

  const registered = new Map();
  const mockApi = {
    config: { dbPath: ":memory:", keyring: KEYRING },
    registerTool(tool) {
      registered.set(tool.name, tool);
    },
  };

  const { store } = register(mockApi);
  try {
    assert.deepEqual(
      [...registered.keys()].sort(),
      ["clawx_device_inventory", "clawx_event_history", "clawx_explain_room", "clawx_room_state"]
    );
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
    store.close();
  }
});
