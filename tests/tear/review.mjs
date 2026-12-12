import { gen, property } from "@anomaly/tear/pbt";
import assert from "node:assert/strict";
import { AdapterStore } from "../../bridge/src/store.mjs";
import { EscalationCoordinator } from "../../bridge/src/escalation.mjs";
import { buildViewModel, renderFlowchartSvg } from "../../bridge/console/app.mjs";
import {
  EPHEMERAL_KEYS,
  KEYRING,
  loadFixture,
  makeEscalationCmd,
} from "../../bridge/test/_helpers.mjs";
import { signMessage } from "../../bridge/src/auth.mjs";
const signed = (m) => signMessage(m, KEYRING);
const snap = () => loadFixture("snapshot_reconnect.json");
const event = gen.int({ min: 1, max: 10000 });
async function check(name, generator, fn) {
  if (process.argv[2] && process.argv[2] !== name) return;
  try {
    const r = await property(generator, async (input) => {
      const store = new AdapterStore({ keyring: name === "bernie" ? EPHEMERAL_KEYS : KEYRING });
      try {
        await fn(store, input);
      } finally {
        store.close();
      }
    }).check({ name, testId: name, seed: 1212, maxRuns: 200, replay: process.argv[3] });
    console.log(name, r.status, r.runs);
  } catch (e) {
    if (!e.propertyReport) throw e;
    console.log(name, e.propertyReport.failure);
    process.exitCode = 1;
  }
}
await check(
  "recovery",
  gen.tuple(event, gen.int({ min: 1, max: 9999 })),
  async (s, [id, delay]) => {
    const snapshot = snap();
    snapshot.active_incident = {
      state: "normal",
      classification: "none",
      event_id: id,
      revision: 3,
      acked: false,
    };
    assert.equal(s.ingest(signed(snapshot), 50000).status, "reconciled");
    const c = new EscalationCoordinator({ store: s, liveDelivery: false });
    const cmd = signed({
      ...makeEscalationCmd({ eventId: id, revision: 2 }),
      target_device_id: "openclaw.bridge",
      target_entity_id: "escalation.upstream",
      locality: "wan",
      params: {
        classification: "room_incident",
        level: "warning_1_escalated",
        urgent: true,
        room_fault: true,
      },
      issued_utc: "2026-11-19T21:00:40Z",
      sent_utc: "2026-11-19T21:00:40Z",
      expires_utc: "2026-11-19T21:01:00Z",
    });
    const now = 50000 + delay;
    const result = await c.handleIngest(cmd, s.ingest(cmd, now), now);
    assert.equal(result.dispatched, false, "obsolete escalation dispatched after recovery");
    assert.equal(s.getRoomState(now).active_incident, null);
  },
);
await check("disconnect", gen.tuple(event, gen.bool()), (s, [id, acked]) => {
  const active_incident = {
    event_id: id,
    state: "warning_1",
    classification: "room_incident",
    acked,
  };
  const svg = renderFlowchartSvg(buildViewModel({ connected: false, state: { active_incident } }));
  assert(
    !/TAP BUOY TO ACKNOWLEDGE|TOUCH ACK CANCELLED TIMER/.test(svg),
    "offline diagram presents cached ACK guidance",
  );
});
await check(
  "duplicateAck",
  gen.tuple(event, gen.int({ min: 2, max: 10 }), gen.bool()),
  (s, [id, n, early]) => {
    const a = signed({ ...loadFixture("ack_buoy_touch.json"), event_id: id });
    const cmd = signed({
      ...loadFixture("cmd_buoy_warning1.json"),
      event_id: id,
      expires_mono_ms: 60000,
    });
    if (!early) s.ingest(cmd, 41000);
    for (let i = 0; i < n; i++) s.ingest(a, 41000);
    if (early) s.ingest(cmd, 41000);
    assert.equal(s.getRoomState(41000).active_incident.acked, true);
    assert.equal(s.getEventHistory({ kind: "ack_event" }).length, 1);
  },
);
await check("history", gen.array(event, { minLength: 2, maxLength: 15 }), (s, ids) => {
  const seen = new Set();
  for (const id of ids) {
    s.ingest(makeEscalationCmd({ eventId: id }), 41000);
    seen.add(id);
  }
  assert.deepEqual(
    s.getEventHistory({ limit: 3 }).map((e) => e.event_id),
    [...seen].slice(-3),
  );
});
await check("bernie", gen.tuple(event, gen.bool(), gen.bool()), async (s, [id, model, account]) => {
  const c = new EscalationCoordinator({
    store: s,
    liveDelivery: true,
    agentModel: model ? "openclaw/bernie" : "openclaw/main",
    discordAccount: account ? "bernie" : "main",
  });
  const calls = [];
  c._postAgentChatCompletion = async (key) => {
    calls.push(key);
    return { ok: true, status: 200 };
  };
  const cmd = signMessage(makeEscalationCmd({ eventId: id, revision: 2 }), EPHEMERAL_KEYS);
  for (const now of [41000, 42000]) await c.handleIngest(cmd, s.ingest(cmd, now), now);
  assert.deepEqual(calls, model && account ? [`agent:bernie:claw-nx-ev${id}-rev2`] : []);
});
await check("retiredBoot", gen.tuple(event, event), (s, [id, seq]) => {
  const a = { ...snap(), qnx_boot_id: "boot-" + id, snapshot_seq: seq };
  const b = { ...a, qnx_boot_id: "next-" + id, snapshot_seq: 1 };
  for (const msg of [a, b]) assert.equal(s.ingest(signed(msg), 50000).status, "reconciled");
  assert.equal(s.ingest(signed({ ...a, snapshot_seq: seq + 1 }), 50001).reason, "retired_boot");
  assert.equal(s.getCurrentBootId(), b.qnx_boot_id);
});
await check("sensor", gen.tuple(event, gen.bool(), gen.bool()), async (s, [id, first, fresh]) => {
  const sensors = [
    { device_id: "buoy.office.1", freshness: "fresh", readings: { temp_c: 17.7 } },
    {
      device_id: "esp8266.office.1",
      freshness: fresh ? "fresh" : "unavailable",
      readings: { temp_c: 29.8 },
    },
  ];
  const state = s.getRoomState.bind(s);
  s.getRoomState = (now) => ({
    ...state(now),
    indoor_sensors: first ? sensors : sensors.reverse(),
  });
  const calls = [];
  const c = new EscalationCoordinator({
    store: s,
    deliverMock: (e) => calls.push(e.discordPayload.content),
  });
  const cmd = makeEscalationCmd({ eventId: id });
  await c.handleIngest(cmd, s.ingest(cmd, 41000), 41000);
  assert.equal(calls.length, 1);
  assert.equal(calls[0].includes("29.8"), fresh);
  assert(!calls[0].includes("17.7"));
});
