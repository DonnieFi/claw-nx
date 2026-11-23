import assert from "node:assert/strict";
import http from "node:http";
import test from "node:test";
import { loadKeyring, signMessage, verifyMessage } from "../src/auth.mjs";
import { EscalationCoordinator } from "../src/escalation.mjs";
import { buildDisplayPersonalityCommand, sanitizePersonalityLine } from "../src/return_path.mjs";
import { AdapterStore } from "../src/store.mjs";
import pluginDefault, { register } from "../src/tools.mjs";

const KEYRING = loadKeyring(new URL("../../protocol/v1/fixtures/test_keyring.json", import.meta.url).pathname);

test("OpenClaw 2026.11.5 plugin lifecycle: discovery avoids binding, full uses api.pluginConfig + registerService + AgentToolResult", async () => {
  assert.equal(pluginDefault.id, "claw-nx-adapter");

  // 1. Discovery mode: registers tools, does not call registerService or bind sockets.
  const discTools = [];
  let discServices = 0;
  register({
    registrationMode: "tool-discovery",
    pluginConfig: { dbPath: ":memory:", listenPort: 0 },
    registerTool(tool) {
      discTools.push(tool);
    },
    registerService() {
      discServices += 1;
    },
  });
  assert.equal(discTools.length, 4);
  assert.equal(discServices, 0);

  // 2. Full Gateway mode: uses api.pluginConfig, registers service, exposes AgentToolResult with cross-clock age.
  const fullTools = new Map();
  let registeredService = null;
  let nowWall = 1_795_391_538_122;
  const store = new AdapterStore({ dbPath: ":memory:", keyring: KEYRING, wallNowMs: () => nowWall });

  register({
    registrationMode: "full",
    config: { gateway: { port: 18789 } },
    pluginConfig: { store, listenHost: "127.0.0.1", listenPort: 0 },
    registerTool(tool) {
      fullTools.set(tool.name, tool);
    },
    registerService(svc) {
      registeredService = svc;
    },
  });

  assert.ok(registeredService, "full mode must register gateway HTTP service");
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
      KEYRING
    );
    const ing = store.ingest(obs);
    assert.equal(ing.status, "accepted");

    // Advance Gateway wall clock by 4785ms while ESP8266 still had 1970-01-01 observed_utc.
    nowWall += 4785;
    const roomTool = fullTools.get("clawx_room_state");
    const agentRes = roomTool.execute("call-1", {});
    assert.ok(Array.isArray(agentRes.content));
    assert.equal(agentRes.content[0].type, "text");
    const parsed = JSON.parse(agentRes.content[0].text);
    assert.equal(parsed.indoor_sensors[0].device_id, "esp8266.office.1");
    assert.equal(parsed.indoor_sensors[0].seq, 4163);
    assert.equal(parsed.indoor_sensors[0].age_ms, 4785);
    assert.equal(parsed.indoor_sensors[0].age_seconds, 4.8);
    assert.equal(parsed.indoor_sensors[0].freshness, "fresh");
  } finally {
    await registeredService.stop();
  }
});

test("Gap 1: OpenClaw-native Discord routing uses sendDurableMessageBatch without direct webhook, and HA escalation uses breathe effect", async () => {
  const store = new AdapterStore({
    dbPath: ":memory:",
    keyring: KEYRING,
    wallNowMs: () => Date.parse("2026-11-22T20:00:05Z"),
  });
  const batchCalls = [];
  const haCalls = [];

  const mockHa = http.createServer((req, res) => {
    let body = "";
    req.on("data", (c) => {
      body += c;
    });
    req.on("end", () => {
      haCalls.push({ url: req.url, auth: req.headers.authorization, body: JSON.parse(body) });
      res.writeHead(200, { "content-type": "application/json" });
      res.end("[]");
    });
  });
  await new Promise((r) => mockHa.listen(0, "127.0.0.1", r));
  const haPort = mockHa.address().port;

  try {
    const esc = new EscalationCoordinator({
      store,
      liveDelivery: true,
      discordTarget: "channel:1546554930553299055",
      discordAccount: "bernie",
      haBaseUrl: `http://127.0.0.1:${haPort}`,
      haToken: "test-token-redacted",
      haEntityId: "light.penny_s_lamp",
      openclawContext: {
        gatewayConfig: { channels: { discord: { enabled: true } } },
        async sendDurableMessageBatch(req) {
          batchCalls.push(req);
          return { status: "sent", receipt: { platformMessageIds: ["msg-oc-1"] } };
        },
      },
    });

    const escCmd = signMessage(
      {
        schema_version: "1.0.0",
        kind: "actuator_command",
        peer_id: "qnx.orchestrator",
        sent_mono_ms: 50000,
        sent_utc: "2026-11-22T20:00:00Z",
        command_id: "cmd-esc-7-2",
        idempotency_key: "ev7-rev2-escalate",
        event_id: 7,
        revision: 2,
        target_device_id: "adapter.openclaw",
        target_entity_id: "escalation.upstream",
        action: "escalate_upstream",
        locality: "local_lan",
        issued_mono_ms: 50000,
        issued_utc: "2026-11-22T20:00:00Z",
        expires_mono_ms: 80000,
        expires_utc: "2026-11-22T20:00:30Z",
        params: { level: "warning_1_escalated", classification: "room_incident" },
        auth: { scheme: "hmac-sha256", key_id: "test-qnx-orchestrator" },
      },
      KEYRING
    );

    const ing = store.ingest(escCmd);
    assert.equal(ing.status, "accepted");
    const res = await esc.handleIngest(escCmd, ing, 50000);

    assert.equal(res.dispatched, true);
    assert.equal(res.record.outcomes.discord.transport, "openclaw_channel_outbound");
    assert.equal(res.record.outcomes.discord.ok, true);
    assert.equal(batchCalls.length, 1);
    assert.equal(batchCalls[0].channel, "discord");
    assert.equal(batchCalls[0].to, "channel:1546554930553299055");
    assert.equal(batchCalls[0].accountId, "bernie");
    assert.match(batchCalls[0].payloads[0].text, /ROOM INCIDENT/);

    assert.equal(haCalls.length, 1);
    assert.equal(haCalls[0].url, "/api/services/light/turn_on");
    assert.equal(haCalls[0].body.entity_id, "light.penny_s_lamp");
    assert.equal(haCalls[0].body.effect, "breathe");
    assert.equal(res.record.outcomes.home_assistant.origin, "openclaw_escalation");
  } finally {
    await new Promise((r) => mockHa.close(r));
    store.close();
  }
});

test("Gap 2: Narrow display_personality return path builds canonical signed protocol/v1 frame and bounds text", () => {
  assert.equal(sanitizePersonalityLine('  Dex says "cool it"\nnow\\please  '), "Dex says cool it now please");
  const built = buildDisplayPersonalityCommand({
    eventId: 3,
    revision: 1,
    text: "Office is heating up faster than a lobster pot -- crack a window or tap Buoy to ACK!",
    ttlMs: 12000,
    nowMs: 1_795_391_600_000,
    keyring: KEYRING,
  });

  assert.equal(built.frame.kind, "actuator_command");
  assert.equal(built.frame.action, "display_personality");
  assert.equal(built.frame.peer_id, "adapter.openclaw");
  assert.equal(built.frame.event_id, 3);
  assert.equal(built.frame.revision, 1);
  assert.ok(built.frame.params.text.length <= 160);
  const ver = verifyMessage(built.frame, KEYRING);
  assert.equal(ver.ok, true, ver.reason);

  assert.throws(() => buildDisplayPersonalityCommand({ eventId: 0, revision: 1, text: "hi", keyring: KEYRING }));
  assert.throws(() => buildDisplayPersonalityCommand({ eventId: 1, revision: 1, text: "   ", keyring: KEYRING }));
});
