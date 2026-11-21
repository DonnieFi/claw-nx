import assert from "node:assert/strict";
import fs from "node:fs";
import http from "node:http";
import path from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";

import { loadKeyring, signMessage } from "../src/auth.mjs";
import { EscalationCoordinator } from "../src/escalation.mjs";
import { createAdapterServer } from "../src/server.mjs";
import { AdapterStore } from "../src/store.mjs";

const HERE = path.dirname(fileURLToPath(import.meta.url));
const REPO = path.resolve(HERE, "../..");
const VALID_DIR = path.join(REPO, "protocol/v1/fixtures/valid");
const KEYRING = loadKeyring(path.join(REPO, "protocol/v1/fixtures/test_keyring.json"));

function loadFixture(name) {
  return JSON.parse(fs.readFileSync(path.join(VALID_DIR, name), "utf8"));
}

function makeEscalationCmd({ eventId = 1, revision = 2, level = "warning_1_escalated", classification = "room_incident", issued = 40000, expires = 60000 }) {
  const base = loadFixture("cmd_buoy_warning1.json");
  base.command_id = `cmd-ev${eventId}-rev${revision}-esc`;
  base.event_id = eventId;
  base.revision = revision;
  base.action = "escalate_upstream";
  base.idempotency_key = `ev${eventId}-rev${revision}-escalate`;
  base.issued_mono_ms = issued;
  base.sent_mono_ms = issued;
  base.expires_mono_ms = expires;
  base.params = { level, classification, mascot: "dex_hot_default" };
  return signMessage(base, KEYRING);
}

test("escalations dispatch to Discord and Home Assistant Penny's lamp, distinguishing weather vs room_incident, with replay dedupe", async () => {
  const store = new AdapterStore({ keyring: KEYRING });
  const mockCalls = [];
  const coord = new EscalationCoordinator({
    store,
    liveDelivery: false,
    haEntityId: "light.penny_lamp",
    deliverMock: (ev) => mockCalls.push(ev),
  });

  try {
    store.ingest(loadFixture("obs_esp8266_room.json"), 10050);
    store.ingest(loadFixture("obs_outdoor_fresh.json"), 12050);

    /* 1. Room incident escalation fires both mock Discord and Penny's lamp. */
    const roomEsc = makeEscalationCmd({ eventId: 1, revision: 2, classification: "room_incident" });
    const ing1 = store.ingest(roomEsc, 41000);
    const d1 = await coord.handleIngest(roomEsc, ing1, 41000);
    assert.equal(d1.dispatched, true);
    assert.equal(mockCalls.length, 1);
    assert.equal(mockCalls[0].copy.roomFault, true);
    assert.equal(mockCalls[0].haPayload.entity_id, "light.penny_lamp");
    assert.deepEqual(mockCalls[0].haPayload.rgb_color, [255, 64, 16]);
    assert.match(mockCalls[0].discordPayload.content, /ROOM INCIDENT/);

    /* 2. Duplicate replay must NOT repeat side effects. */
    const ingDup = store.ingest(roomEsc, 42000);
    const dDup = await coord.handleIngest(roomEsc, ingDup, 42000);
    assert.equal(dDup.dispatched, false);
    assert.equal(mockCalls.length, 1);

    /* 3. Reconnect state_snapshot with suppress_obsolete_urgent must NOT trigger side effects. */
    const snap = loadFixture("snapshot_reconnect.json");
    const ingSnap = store.ingest(snap, 50000);
    const dSnap = await coord.handleIngest(snap, ingSnap, 50000);
    assert.equal(dSnap.dispatched, false);
    assert.equal(mockCalls.length, 1);

    /* 4. Weather-classified escalation must label weather and NEVER call it a room fault. */
    const wxEsc = makeEscalationCmd({ eventId: 2, revision: 2, classification: "weather", issued: 70000, expires: 90000 });
    const ingWx = store.ingest(wxEsc, 71000);
    const dWx = await coord.handleIngest(wxEsc, ingWx, 71000);
    assert.equal(dWx.dispatched, true);
    assert.equal(mockCalls.length, 2);
    assert.equal(mockCalls[1].copy.roomFault, false);
    assert.deepEqual(mockCalls[1].haPayload.rgb_color, [255, 190, 40]);
    assert.match(mockCalls[1].discordPayload.content, /WEATHER ADVISORY/);
    assert.match(mockCalls[1].discordPayload.content, /not a room fault/i);

    /* 5. Expired escalation produces ZERO external side effects. */
    const expEsc = makeEscalationCmd({ eventId: 3, revision: 2, issued: 10000, expires: 20000 });
    const ingExp = store.ingest(expEsc, 95000);
    const dExp = await coord.handleIngest(expEsc, ingExp, 95000);
    assert.equal(dExp.dispatched, false);
    assert.equal(mockCalls.length, 2);
  } finally {
    store.close();
  }
});

test("bounded Lobster Dex personality stays token-free by default and rejects late/stale/post-recovery text", async () => {
  const store = new AdapterStore({ keyring: KEYRING });
  try {
    const w1 = loadFixture("cmd_buoy_warning1.json");
    store.ingest(w1, 25005);

    /* 1. Default mode: zero generation calls / zero tokens, immediate local default. */
    let genCalls = 0;
    const tokenFree = new EscalationCoordinator({
      store,
      enableGeneration: false,
      generatePersonality: async () => {
        genCalls += 1;
        return "Should not run";
      },
    });
    const r0 = await tokenFree.resolvePersonality({
      eventId: 1,
      revision: 1,
      level: "warning_1",
      classification: "room_incident",
      nowMonoMs: 26000,
    });
    assert.equal(r0.source, "local_default");
    assert.equal(r0.tokens_used, 0);
    assert.equal(genCalls, 0);

    /* 2. Fast generation matching (event_id=1, revision=1) within deadline is accepted & sanitized. */
    const fastCoord = new EscalationCoordinator({
      store,
      enableGeneration: true,
      personalityDeadlineMs: 1000,
      generatePersonality: async () => "Dex says:\n\tcrack a window — office is toasty!",
    });
    const rFast = await fastCoord.resolvePersonality({
      eventId: 1,
      revision: 1,
      level: "warning_1",
      classification: "room_incident",
      nowMonoMs: 26000,
    });
    assert.equal(rFast.accepted, true);
    assert.equal(rFast.source, "generated");
    assert.equal(rFast.text, "Dex says: crack a window — office is toasty!");

    /* 3. Slow generation exceeding deadline falls back cleanly. */
    let fakeClock = 10000;
    const slowCoord = new EscalationCoordinator({
      store,
      enableGeneration: true,
      personalityDeadlineMs: 500,
      wallNowMs: () => fakeClock,
      generatePersonality: async () => {
        fakeClock += 2000;
        return "Too late!";
      },
    });
    const rSlow = await slowCoord.resolvePersonality({
      eventId: 1,
      revision: 1,
      level: "warning_1",
      classification: "room_incident",
      nowMonoMs: 27000,
    });
    assert.equal(rSlow.accepted, false);
    assert.equal(rSlow.reason, "personality_deadline_expired");

    /* 4. Stale revision (incident escalated to rev 2 while LLM was thinking) is rejected. */
    const raceCoord = new EscalationCoordinator({
      store,
      enableGeneration: true,
      personalityDeadlineMs: 2000,
      generatePersonality: async () => {
        /* Severity escalates to revision 2 before generator finishes. */
        store.ingest(makeEscalationCmd({ eventId: 1, revision: 2, level: "warning_2", issued: 28000, expires: 45000 }), 28010);
        return "Mild warning 1 joke";
      },
    });
    const rStale = await raceCoord.resolvePersonality({
      eventId: 1,
      revision: 1,
      level: "warning_1",
      classification: "room_incident",
      nowMonoMs: 28020,
    });
    assert.equal(rStale.accepted, false);
    assert.equal(rStale.reason, "stale_revision");
    assert.equal(rStale.text, null);

    /* 5. Post-recovery (clear_alert arrived while LLM was thinking) is rejected. */
    const clearCmd = loadFixture("cmd_buoy_warning1.json");
    clearCmd.command_id = "cmd-ev1-rev3-clear";
    clearCmd.revision = 3;
    clearCmd.action = "clear_alert";
    clearCmd.idempotency_key = "ev1-rev3-clear";
    clearCmd.issued_mono_ms = 30000;
    clearCmd.sent_mono_ms = 30000;
    clearCmd.expires_mono_ms = 45000;
    clearCmd.params = { level: "normal" };
    const signedClear = signMessage(clearCmd, KEYRING);

    const clearRaceCoord = new EscalationCoordinator({
      store,
      enableGeneration: true,
      personalityDeadlineMs: 2000,
      generatePersonality: async () => {
        store.ingest(signedClear, 30010);
        return "Late alert quip after room cooled!";
      },
    });
    const rCleared = await clearRaceCoord.resolvePersonality({
      eventId: 1,
      revision: 2,
      level: "warning_2",
      classification: "room_incident",
      nowMonoMs: 30020,
    });
    assert.equal(rCleared.accepted, false);
    assert.equal(rCleared.reason, "incident_cleared");
  } finally {
    store.close();
  }
});

test("live HTTP escalation mode delivers to mock Discord + Home Assistant servers via /ingest", async () => {
  const received = [];
  const mockSvc = http.createServer((req, res) => {
    const chunks = [];
    req.on("data", (c) => chunks.push(c));
    req.on("end", () => {
      received.push({
        url: req.url,
        auth: req.headers.authorization || null,
        body: JSON.parse(Buffer.concat(chunks).toString("utf8")),
      });
      res.writeHead(200, { "content-type": "application/json" });
      res.end('{"ok":true}');
    });
  });

  await new Promise((r) => mockSvc.listen(0, "127.0.0.1", r));
  const svcPort = mockSvc.address().port;

  const store = new AdapterStore({ keyring: KEYRING });
  const escalation = new EscalationCoordinator({
    store,
    liveDelivery: true,
    discordWebhookUrl: `http://127.0.0.1:${svcPort}/discord`,
    haBaseUrl: `http://127.0.0.1:${svcPort}`,
    haToken: "test-ha-token",
    haEntityId: "light.penny_lamp",
  });
  const server = createAdapterServer({ store, escalation });
  await new Promise((r) => server.listen(0, "127.0.0.1", r));
  const apiPort = server.address().port;

  try {
    const esc = makeEscalationCmd({ eventId: 1, revision: 2, level: "warning_2", classification: "room_incident", issued: 40000, expires: 60000 });
    const resp = await fetch(`http://127.0.0.1:${apiPort}/ingest?now_mono_ms=41000`, {
      method: "POST",
      headers: { "content-type": "application/json" },
      body: JSON.stringify(esc),
    });
    assert.equal(resp.status, 200);
    const body = await resp.json();
    assert.equal(body.status, "accepted");
    assert.equal(body.escalation.dispatched, true);
    assert.equal(body.escalation.record.outcomes.discord.ok, true);
    assert.equal(body.escalation.record.outcomes.home_assistant.ok, true);

    assert.equal(received.length, 2);
    const discordReq = received.find((r) => r.url === "/discord");
    const haReq = received.find((r) => r.url === "/api/services/light/turn_on");
    assert.ok(discordReq);
    assert.ok(haReq);
    assert.equal(haReq.auth, "Bearer test-ha-token");
    assert.equal(haReq.body.entity_id, "light.penny_lamp");

    const escList = await (await fetch(`http://127.0.0.1:${apiPort}/api/escalations`)).json();
    assert.equal(escList.deliveries.length, 1);
  } finally {
    await new Promise((r) => server.close(r));
    await new Promise((r) => mockSvc.close(r));
    store.close();
  }
});

test("multi-Buoy WARNING_2 dedupe, stale revision rejection, post-timeout rejection/clear safety, reboot snapshot reset, and secret-free error reporting", async () => {
  const store = new AdapterStore({ keyring: KEYRING });
  const mockCalls = [];
  const coord = new EscalationCoordinator({
    store,
    liveDelivery: false,
    deliverMock: (ev) => mockCalls.push(ev),
  });

  try {
    /* 1. Multi-Buoy display_alert (warning_2) + escalate_upstream on SAME (event_id=1, rev=3)
     *    must dispatch Discord + HA strictly ONCE (Finding #4). */
    const buoy1W2 = loadFixture("cmd_buoy_warning1.json");
    buoy1W2.command_id = "cmd-ev1-rev3-buoy1";
    buoy1W2.event_id = 1;
    buoy1W2.revision = 3;
    buoy1W2.action = "display_alert";
    buoy1W2.idempotency_key = "ev1-rev3-buoy1";
    buoy1W2.issued_mono_ms = 50000;
    buoy1W2.sent_mono_ms = 50000;
    buoy1W2.expires_mono_ms = 70000;
    buoy1W2.params = { level: "warning_2", classification: "room_incident" };
    const signedB1 = signMessage(buoy1W2, KEYRING);

    const buoy2W2 = structuredClone(buoy1W2);
    buoy2W2.command_id = "cmd-ev1-rev3-buoy2";
    buoy2W2.target_device_id = "buoy.hallway.2";
    buoy2W2.target_entity_id = "buoy.hallway";
    buoy2W2.idempotency_key = "ev1-rev3-buoy2";
    const signedB2 = signMessage(buoy2W2, KEYRING);

    const escW2 = makeEscalationCmd({ eventId: 1, revision: 3, level: "warning_2", classification: "room_incident", issued: 50010, expires: 70010 });

    const r1 = await coord.handleIngest(signedB1, store.ingest(signedB1, 50020), 50020);
    const r2 = await coord.handleIngest(signedB2, store.ingest(signedB2, 50025), 50025);
    const r3 = await coord.handleIngest(escW2, store.ingest(escW2, 50030), 50030);
    assert.equal(r1.dispatched, true);
    assert.equal(r2.dispatched, false);
    assert.equal(r2.reason, "already_dispatched");
    assert.equal(r3.dispatched, false);
    assert.equal(r3.reason, "already_dispatched");
    assert.equal(mockCalls.length, 1);

    /* 2. Restarting coordinator on same SQLite store keeps dedupe durable (Finding #16). */
    const coord2 = new EscalationCoordinator({
      store,
      liveDelivery: false,
      deliverMock: (ev) => mockCalls.push(ev),
    });
    const rRestart = await coord2.handleIngest(escW2, { status: "accepted" }, 50040);
    assert.equal(rRestart.dispatched, false);
    assert.equal(rRestart.reason, "already_dispatched");
    assert.equal(mockCalls.length, 1);

    /* 3. Out-of-order stale revision (rev=2 after rev=3 active) ignored by BOTH store & coordinator (Finding #5). */
    const staleRev2 = makeEscalationCmd({ eventId: 1, revision: 2, level: "warning_1_escalated", issued: 50050, expires: 70050 });
    const ingStale = store.ingest(staleRev2, 50060);
    assert.equal(ingStale.status, "ignored");
    assert.equal(ingStale.reason, "stale_revision");
    const directStale = await coord.handleIngest(staleRev2, { status: "accepted" }, 50060);
    assert.equal(directStale.dispatched, false);
    assert.equal(directStale.reason, "stale_revision");

    /* 4. Post-timeout rejection causes zero UnhandledPromiseRejection + cleared incident returns text: null (Findings #6, #24). */
    let abortSeen = false;
    const timeoutRejectCoord = new EscalationCoordinator({
      store,
      enableGeneration: true,
      personalityDeadlineMs: 500,
      generatePersonality: ({ signal }) =>
        new Promise((_, reject) => {
          signal?.addEventListener("abort", () => {
            abortSeen = true;
            setTimeout(() => reject(new Error("late_llm_failure")), 5);
          });
        }),
    });
    const rTimeout = await timeoutRejectCoord.resolvePersonality({
      eventId: 1,
      revision: 3,
      level: "warning_2",
      classification: "room_incident",
      nowMonoMs: 50100,
    });
    await new Promise((r) => setTimeout(r, 20));
    assert.equal(abortSeen, true);
    assert.equal(rTimeout.accepted, false);
    assert.equal(rTimeout.reason, "personality_deadline_expired");

    /* Clear during timeout wait -> returns text: null instead of fallback copy (Finding #24). */
    let fakeClock = 1000;
    const clearDuringTimeout = new EscalationCoordinator({
      store,
      enableGeneration: true,
      personalityDeadlineMs: 500,
      wallNowMs: () => fakeClock,
      generatePersonality: async () => {
        fakeClock += 1500;
        const clearCmd = loadFixture("cmd_buoy_warning1.json");
        clearCmd.command_id = "cmd-ev1-rev4-clear";
        clearCmd.event_id = 1;
        clearCmd.revision = 4;
        clearCmd.action = "clear_alert";
        clearCmd.idempotency_key = "ev1-rev4-clear";
        clearCmd.issued_mono_ms = 51000;
        clearCmd.sent_mono_ms = 51000;
        clearCmd.expires_mono_ms = 71000;
        clearCmd.params = { level: "normal" };
        store.ingest(signMessage(clearCmd, KEYRING), 51010);
        return "Too late after clear";
      },
    });
    const rClearedTimeout = await clearDuringTimeout.resolvePersonality({
      eventId: 1,
      revision: 3,
      level: "warning_2",
      classification: "room_incident",
      nowMonoMs: 51020,
    });
    assert.equal(rClearedTimeout.accepted, false);
    assert.equal(rClearedTimeout.reason, "incident_cleared");
    assert.equal(rClearedTimeout.text, null);

    /* 5. QNX reboot snapshot resets higher prior-boot event_id=9 so new boot event_id=1 wins (Finding #18). */
    const oldBootSnap = loadFixture("snapshot_reconnect.json");
    oldBootSnap.qnx_boot_id = "qnx-boot-old";
    oldBootSnap.snapshot_seq = 1;
    oldBootSnap.active_incident = { event_id: 9, revision: 4, state: "warning_2", classification: "room_incident", acked: false };
    store.ingest(signMessage(oldBootSnap, KEYRING), 52000);
    assert.equal(store.getRoomState(52000).active_incident.event_id, 9);

    const newBootSnap = loadFixture("snapshot_reconnect.json");
    newBootSnap.qnx_boot_id = "qnx-boot-new";
    newBootSnap.snapshot_seq = 1;
    newBootSnap.active_incident = { event_id: 1, revision: 1, state: "warning_1", classification: "weather", acked: false };
    store.ingest(signMessage(newBootSnap, KEYRING), 53000);
    const afterReboot = store.getRoomState(53000);
    assert.equal(afterReboot.active_incident.event_id, 1);
    assert.equal(afterReboot.active_incident.revision, 1);
    assert.equal(afterReboot.active_incident.state, "warning_1");
    assert.equal(afterReboot.active_incident.classification, "weather");

    /* 6. Sanitized fetch error never leaks Discord webhook token (Finding #17). */
    const secretToken = "SUPER_SECRET_DISCORD_WEBHOOK_TOKEN_999";
    const errCoord = new EscalationCoordinator({
      store,
      liveDelivery: true,
      discordWebhookUrl: `http://127.0.0.1:1/api/webhooks/12345/${secretToken}`,
      httpTimeoutMs: 250,
    });
    const newBootEsc = makeEscalationCmd({ eventId: 1, revision: 2, level: "warning_1_escalated", issued: 54000, expires: 74000 });
    const ingNew = store.ingest(newBootEsc, 54010);
    const resErr = await errCoord.handleIngest(newBootEsc, ingNew, 54010);
    assert.equal(resErr.dispatched, true);
    assert.equal(resErr.record.outcomes.discord.ok, false);
    assert.ok(!String(resErr.record.outcomes.discord.error).includes(secretToken));
  } finally {
    store.close();
  }
});
