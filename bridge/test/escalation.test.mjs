import assert from "node:assert/strict";
import fs from "node:fs";
import http from "node:http";
import os from "node:os";
import path from "node:path";
import test from "node:test";

import { signMessage, verifyMessage } from "../src/auth.mjs";
import { EscalationCoordinator, createEscalationFromEnv } from "../src/escalation.mjs";
import { buildDisplayPersonalityCommand, sanitizePersonalityLine } from "../src/return_path.mjs";
import { createAdapterServer } from "../src/server.mjs";
import { AdapterStore } from "../src/store.mjs";
import { KEYRING, listenLocal, loadFixture, makeEscalationCmd, postJson } from "./_helpers.mjs";

test("mock escalations distinguish room_incident vs weather, dedupe multi-Buoy/restarts, and respect expiry/snapshots", async () => {
  const store = new AdapterStore({ keyring: KEYRING });
  const mockCalls = [];
  const coord = new EscalationCoordinator({
    store,
    liveDelivery: false,
    haEntityId: "light.penny_s_lamp",
    deliverMock: (ev) => mockCalls.push(ev),
  });

  try {
    store.ingest(loadFixture("obs_esp8266_room.json"), 10050);
    store.ingest(loadFixture("obs_outdoor_fresh.json"), 12050);

    /* Room incident + replay dedupe + reconnect snapshot suppression */
    const roomEsc = makeEscalationCmd({ eventId: 1, revision: 2, classification: "room_incident" });
    assert.equal((await coord.handleIngest(roomEsc, store.ingest(roomEsc, 41000), 41000)).dispatched, true);
    assert.equal(mockCalls[0].copy.roomFault, true);
    assert.equal(mockCalls[0].haPayload.entity_id, "light.penny_s_lamp");
    assert.equal(mockCalls[0].haPayload.effect, "breathe");
    assert.match(mockCalls[0].discordPayload.content, /ROOM INCIDENT/);

    assert.equal((await coord.handleIngest(roomEsc, store.ingest(roomEsc, 42000), 42000)).dispatched, false);
    const snap = loadFixture("snapshot_reconnect.json");
    assert.equal((await coord.handleIngest(snap, store.ingest(snap, 50000), 50000)).dispatched, false);

    /* Weather advisory never claims room fault */
    const wxEsc = makeEscalationCmd({ eventId: 2, revision: 2, classification: "weather", issued: 70000, expires: 90000 });
    assert.equal((await coord.handleIngest(wxEsc, store.ingest(wxEsc, 71000), 71000)).dispatched, true);
    assert.equal(mockCalls[1].copy.roomFault, false);
    assert.match(mockCalls[1].discordPayload.content, /WEATHER ADVISORY/);
    assert.match(mockCalls[1].discordPayload.content, /not a room fault/i);

    /* Expired escalation -> zero side effects */
    const expEsc = makeEscalationCmd({ eventId: 3, revision: 2, issued: 10000, expires: 20000 });
    assert.equal((await coord.handleIngest(expEsc, store.ingest(expEsc, 95000), 95000)).dispatched, false);

    /* Multi-Buoy WARNING_2 dedupe + restart durability + stale revision rejection */
    const buoy1W2 = loadFixture("cmd_buoy_warning1.json");
    Object.assign(buoy1W2, {
      command_id: "cmd-ev4-rev3-b1",
      event_id: 4,
      revision: 3,
      action: "display_alert",
      idempotency_key: "ev4-rev3-b1",
      issued_mono_ms: 100000,
      sent_mono_ms: 100000,
      expires_mono_ms: 120000,
      params: { level: "warning_2", classification: "room_incident" },
    });
    const signedB1 = signMessage(buoy1W2, KEYRING);
    const signedB2 = signMessage({ ...structuredClone(buoy1W2), command_id: "cmd-ev4-rev3-b2", target_device_id: "buoy.hallway.2", target_entity_id: "buoy.hallway", idempotency_key: "ev4-rev3-b2" }, KEYRING);
    const escW2 = makeEscalationCmd({ eventId: 4, revision: 3, level: "warning_2", issued: 100010, expires: 120010 });

    assert.equal((await coord.handleIngest(signedB1, store.ingest(signedB1, 100020), 100020)).dispatched, true);
    assert.equal((await coord.handleIngest(signedB2, store.ingest(signedB2, 100025), 100025)).reason, "already_dispatched");
    assert.equal((await coord.handleIngest(escW2, store.ingest(escW2, 100030), 100030)).reason, "already_dispatched");

    const coordRestarted = new EscalationCoordinator({ store, liveDelivery: false, deliverMock: (ev) => mockCalls.push(ev) });
    assert.equal(coordRestarted.lampActiveByEscalation, true);
    assert.equal((await coordRestarted.handleIngest(escW2, { status: "accepted" }, 100040)).reason, "already_dispatched");

    const staleRev2 = makeEscalationCmd({ eventId: 4, revision: 2, issued: 100050, expires: 120050 });
    assert.equal(store.ingest(staleRev2, 100060).reason, "stale_revision");
    assert.equal((await coord.handleIngest(staleRev2, { status: "accepted" }, 100060)).reason, "stale_revision");
    assert.equal(mockCalls.length, 3);
  } finally {
    store.close();
  }
});

test("live HTTP, OpenClaw-native sendDurableMessageBatch, recovery lamp clear, and secret-free errors", async () => {
  const received = [];
  const mockSvc = await listenLocal(
    http.createServer((req, res) => {
      const chunks = [];
      req.on("data", (c) => chunks.push(c));
      req.on("end", () => {
        received.push({ url: req.url, auth: req.headers.authorization || null, body: JSON.parse(Buffer.concat(chunks).toString("utf8")) });
        res.writeHead(200, { "content-type": "application/json" });
        res.end('{"ok":true}');
      });
    }),
  );
  const batchCalls = [];
  const store = new AdapterStore({ keyring: KEYRING });
  const escalation = new EscalationCoordinator({
    store,
    liveDelivery: true,
    discordTarget: "channel:1546554930553299055",
    discordAccount: "bernie",
    haBaseUrl: mockSvc.base,
    haToken: "test-ha-token",
    haEntityId: "light.penny_s_lamp",
    openclawContext: {
      gatewayConfig: { channels: { discord: { enabled: true } } },
      async sendDurableMessageBatch(req) {
        batchCalls.push(req);
        return { status: "sent", receipt: { platformMessageIds: ["msg-oc-1"] } };
      },
    },
  });
  const api = await listenLocal(createAdapterServer({ store, escalation }));

  try {
    const esc = makeEscalationCmd({ eventId: 1, revision: 2, level: "warning_2", issued: 40000, expires: 60000 });
    const body = await (await postJson(`${api.base}/ingest?now_mono_ms=41000`, esc)).json();
    assert.equal(body.escalation.dispatched, true);
    assert.equal(body.escalation.record.outcomes.discord.transport, "openclaw_channel_outbound");
    assert.equal(batchCalls.length, 1);
    assert.equal(batchCalls[0].accountId, "bernie");
    assert.equal(received[0].url, "/api/services/light/turn_on");
    assert.equal(received[0].body.effect, "breathe");

    /* Recovery snapshot turns lamp off and clears persisted lampActiveByEscalation. */
    const recSnap = loadFixture("snapshot_reconnect.json");
    Object.assign(recSnap, {
      snapshot_id: "snap-qnx-boot1-seq9",
      snapshot_seq: 9,
      captured_mono_ms: 42000,
      active_incident: { event_id: 1, revision: 2, state: "normal", classification: "none", acked: false },
    });
    const clearBody = await (await postJson(`${api.base}/ingest?now_mono_ms=42000`, signMessage(recSnap, KEYRING))).json();
    assert.equal(clearBody.escalation.cleared, true);
    assert.equal(received[1].url, "/api/services/light/turn_off");
    assert.equal(store.getLampActiveByEscalation(), false);

    /* Sanitized fetch error never leaks webhook secret. */
    const secretToken = "SUPER_SECRET_DISCORD_WEBHOOK_TOKEN_999";
    const errCoord = new EscalationCoordinator({
      store,
      liveDelivery: true,
      discordWebhookUrl: `http://127.0.0.1:1/api/webhooks/12345/${secretToken}`,
      httpTimeoutMs: 200,
    });
    const esc2 = makeEscalationCmd({ eventId: 2, revision: 2, issued: 50000, expires: 70000 });
    const resErr = await errCoord.handleIngest(esc2, store.ingest(esc2, 50010), 50010);
    assert.equal(resErr.record.outcomes.discord.ok, false);
    assert.ok(!String(resErr.record.outcomes.discord.error).includes(secretToken));
  } finally {
    await api.close();
    await mockSvc.close();
    store.close();
  }
});

test("agentModel async delegation stays within QNX 500ms budget, persists lamp active across restart, and handles QNX reboot", async () => {
  const agentCalls = [];
  const mockGw = await listenLocal(
    http.createServer((req, res) => {
      const chunks = [];
      req.on("data", (c) => chunks.push(c));
      req.on("end", () => {
        agentCalls.push({
          url: req.url,
          user: req.headers["x-forwarded-user"],
          sessionKey: req.headers["x-openclaw-session-key"],
          body: JSON.parse(Buffer.concat(chunks).toString("utf8")),
        });
        setTimeout(() => {
          res.writeHead(200, { "content-type": "application/json" });
          res.end(JSON.stringify({ id: `chatcmpl_${agentCalls.length}`, choices: [{ message: { content: "Discord msg 999; HA HTTP 200." } }] }));
        }, 80);
      });
    }),
  );

  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "clawx-esc-"));
  const dbPath = path.join(tmpDir, "esc.sqlite");
  const store1 = new AdapterStore({ dbPath, keyring: KEYRING });
  const envCoord = createEscalationFromEnv(
    store1,
    {
      CLAWX_ESCALATION_LIVE: "true",
      CLAWX_AGENT_MODEL: "openclaw/bernie",
      CLAWX_AGENT_URL: `${mockGw.base}/v1/chat/completions`,
      CLAWX_HA_LIGHT_ENTITY: "light.floor_lamp",
      CLAWX_DISCORD_ACCOUNT: "bernie",
      CLAWX_DISCORD_TARGET: "channel:1546554930553299055",
    },
    { gatewayConfig: { gateway: { port: mockGw.port, auth: { mode: "trusted-proxy", trustedProxy: { allowUsers: ["owner@example.com"] } } } } },
  );
  const api = await listenLocal(createAdapterServer({ store: store1, escalation: envCoord }));

  try {
    const esc = makeEscalationCmd({ eventId: 1, revision: 2, issued: 40000, expires: 60000 });
    const t0 = Date.now();
    const body = await (await postJson(`${api.base}/ingest?now_mono_ms=41000`, esc)).json();
    assert.ok(Date.now() - t0 < 100);
    assert.equal(body.escalation.mode, "agent_async");
    await envCoord.waitForPending();
    assert.equal(agentCalls.length, 1);
    assert.equal(agentCalls[0].user, "owner@example.com");
    assert.match(agentCalls[0].body.messages[0].content, /floor lamp is flashing red 3 times/);
    assert.equal(store1.getLampActiveByEscalation(), true);
  } finally {
    await envCoord.waitForPending();
    await api.close();
    store1.close();
  }

  /* Restart adapter on same SQLite DB -> recovery snapshot STILL triggers agent turn_off! */
  const store2 = new AdapterStore({ dbPath, keyring: KEYRING });
  const esc2 = new EscalationCoordinator({
    store: store2,
    liveDelivery: true,
    agentModel: "openclaw/bernie",
    agentUrl: `${mockGw.base}/v1/chat/completions`,
    haEntityId: "light.floor_lamp",
  });
  const api2 = await listenLocal(createAdapterServer({ store: store2, escalation: esc2 }));
  try {
    const recSnap = loadFixture("snapshot_reconnect.json");
    Object.assign(recSnap, { snapshot_id: "snap-10", snapshot_seq: 10, captured_mono_ms: 42000, active_incident: { event_id: 1, revision: 2, state: "normal", classification: "none", acked: false } });
    const clearBody = await (await postJson(`${api2.base}/ingest?now_mono_ms=42000`, signMessage(recSnap, KEYRING))).json();
    assert.equal(clearBody.escalation.cleared, true);
    await esc2.waitForPending();
    assert.equal(agentCalls.length, 2);
    assert.match(agentCalls[1].body.messages[0].content, /turn_off/);

    /* Rebooting QNX resets boot generation so fresh event_id=1 rev=2 dispatches cleanly. */
    const b2s1 = Object.assign(loadFixture("snapshot_reconnect.json"), { qnx_boot_id: "qnx-boot-2", snapshot_id: "b2-1", snapshot_seq: 1, captured_mono_ms: 50000, active_incident: { event_id: 0, revision: 0, state: "normal", classification: "none", acked: false } });
    await postJson(`${api2.base}/ingest?now_mono_ms=50000`, signMessage(b2s1, KEYRING));
    const escBoot2 = makeEscalationCmd({ eventId: 1, revision: 2, issued: 52000, expires: 72000 });
    const b2Res = await (await postJson(`${api2.base}/ingest?now_mono_ms=52000`, escBoot2)).json();
    assert.equal(b2Res.escalation.dispatched, true);
    await esc2.waitForPending();
  } finally {
    await esc2.waitForPending();
    await api2.close();
    await mockGw.close();
    store2.close();
    fs.rmSync(tmpDir, { recursive: true, force: true });
  }
});

test("bounded Lobster Dex personality stays token-free by default, rejects late/stale/cleared output, and builds signed return_path frames", async () => {
  const store = new AdapterStore({ keyring: KEYRING });
  try {
    store.ingest(loadFixture("cmd_buoy_warning1.json"), 25005);

    let genCalls = 0;
    const tokenFree = new EscalationCoordinator({ store, enableGeneration: false, generatePersonality: async () => ((genCalls += 1), "nope") });
    const r0 = await tokenFree.resolvePersonality({ eventId: 1, revision: 1, level: "warning_1", classification: "room_incident", nowMonoMs: 26000 });
    assert.equal(r0.source, "local_default");
    assert.equal(r0.tokens_used, 0);
    assert.equal(genCalls, 0);

    const fast = new EscalationCoordinator({ store, enableGeneration: true, personalityDeadlineMs: 1000, generatePersonality: async () => "Dex:\n\tcrack a window!" });
    const rFast = await fast.resolvePersonality({ eventId: 1, revision: 1, level: "warning_1", classification: "room_incident", nowMonoMs: 26000 });
    assert.equal(rFast.accepted, true);
    assert.equal(rFast.text, "Dex: crack a window!");

    /* Timeout + late rejection does not crash Node.js */
    let abortSeen = false;
    const timedOut = new EscalationCoordinator({
      store,
      enableGeneration: true,
      personalityDeadlineMs: 500,
      generatePersonality: ({ signal }) =>
        new Promise((_, reject) => {
          signal?.addEventListener("abort", () => {
            abortSeen = true;
            setTimeout(() => reject(new Error("late_llm_err")), 5);
          });
        }),
    });
    const rTo = await timedOut.resolvePersonality({ eventId: 1, revision: 1, level: "warning_1", classification: "room_incident", nowMonoMs: 27000 });
    await new Promise((r) => setTimeout(r, 20));
    assert.equal(abortSeen, true);
    assert.equal(rTo.reason, "personality_deadline_expired");

    /* Stale revision + cleared incident return text: null */
    const raceStale = new EscalationCoordinator({
      store,
      enableGeneration: true,
      personalityDeadlineMs: 1000,
      generatePersonality: async () => {
        store.ingest(makeEscalationCmd({ eventId: 1, revision: 2, level: "warning_2", issued: 28000, expires: 45000 }), 28010);
        return "Mild w1 joke";
      },
    });
    const rStale = await raceStale.resolvePersonality({ eventId: 1, revision: 1, level: "warning_1", classification: "room_incident", nowMonoMs: 28020 });
    assert.equal(rStale.reason, "stale_revision");
    assert.equal(rStale.text, null);

    const clearCmd = Object.assign(loadFixture("cmd_buoy_warning1.json"), {
      command_id: "cmd-ev1-rev3-clear",
      revision: 3,
      action: "clear_alert",
      idempotency_key: "ev1-rev3-clear",
      issued_mono_ms: 30000,
      sent_mono_ms: 30000,
      expires_mono_ms: 45000,
      params: { level: "normal" },
    });
    const raceClear = new EscalationCoordinator({
      store,
      enableGeneration: true,
      personalityDeadlineMs: 1000,
      generatePersonality: async () => {
        store.ingest(signMessage(clearCmd, KEYRING), 30010);
        return "Too late after clear";
      },
    });
    const rClear = await raceClear.resolvePersonality({ eventId: 1, revision: 2, level: "warning_2", classification: "room_incident", nowMonoMs: 30020 });
    assert.equal(rClear.reason, "incident_cleared");
    assert.equal(rClear.text, null);

    /* Narrow display_personality return-path frame signing */
    assert.equal(sanitizePersonalityLine('  Dex "cool it"\nnow\\please  '), "Dex cool it now please");
    const built = buildDisplayPersonalityCommand({ eventId: 3, revision: 1, text: "Office heating up -- tap Buoy to ACK!", ttlMs: 12000, nowMs: 1_795_391_600_000, keyring: KEYRING });
    assert.equal(built.frame.action, "display_personality");
    assert.equal(verifyMessage(built.frame, KEYRING).ok, true);
    assert.throws(() => buildDisplayPersonalityCommand({ eventId: 0, revision: 1, text: "hi", keyring: KEYRING }));
    assert.throws(() => buildDisplayPersonalityCommand({ eventId: 1, revision: 1, text: "   ", keyring: KEYRING }));
  } finally {
    store.close();
  }
});
