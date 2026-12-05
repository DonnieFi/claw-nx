/**
 * OpenClaw escalation dispatcher (Discord + Home Assistant lighting) and bounded
 * Lobster Dex personality coordinator (claw-nx-pxl.8).
 *
 * Guarantees:
 * - Zero LLM token usage by default (enableGeneration: false uses local immediate Dex defaults).
 * - Weather-classified heat is explicitly labeled "weather" and NEVER called a room fault.
 * - Offline history / duplicate replays / reconnect snapshots never trigger obsolete side effects.
 * - Late personality output (past 15s deadline, or stale event_id/revision, or after recovery)
 *   is strictly rejected and cannot overwrite severity or recovery.
 */

const LOCAL_DEX_DEFAULTS = {
  warning_1: {
    room_incident: "Office warming fast while outside is cooler — tap any Buoy to acknowledge.",
    weather: "Warm weather day — office and outside are both elevated (weather advisory).",
    unknown: "Office warming above threshold (outdoor weather context unavailable).",
  },
  warning_1_escalated: {
    room_incident: "Unacknowledged room heat incident — escalating to Discord and lamp indicator.",
    weather: "Unacknowledged warm-weather alert — escalating as weather advisory (not a room fault).",
    unknown: "Unacknowledged room heat alert (outdoor context unknown) — escalating upstream.",
  },
  warning_2: {
    room_incident: "URGENT room heat incident — all Buoys, lamp indicator, and Discord notified.",
    weather: "URGENT warm-weather heat alert — outdoor also hot (weather advisory, not a room fault).",
    unknown: "URGENT room heat alert (outdoor context unknown) — all paths notified.",
  },
};

function sanitizeQuip(text) {
  if (typeof text !== "string") return "";
  return text
    .replace(/[\x00-\x1f\x7f]+/g, " ")
    .replace(/\s+/g, " ")
    .trim()
    .slice(0, 160);
}

export function buildEscalationCopy({ eventId, revision, level, classification, indoorTempC, outdoorTempC }) {
  const cls = classification || "unknown";
  const lvl = level || "warning_1_escalated";
  const tempInfo =
    typeof indoorTempC === "number"
      ? `Indoor ${indoorTempC.toFixed(1)}°C` +
        (typeof outdoorTempC === "number" ? ` vs outdoor ${outdoorTempC.toFixed(1)}°C` : " (outdoor unknown)")
      : "Indoor threshold exceeded";

  if (cls === "weather") {
    return {
      title: lvl === "warning_2" ? "CLAW-NX URGENT WEATHER ADVISORY" : "CLAW-NX WEATHER ADVISORY",
      message: `${tempInfo} — both indoor and outdoor are elevated (weather, not a room fault). [ev=${eventId} rev=${revision}]`,
      rgbColor: [255, 190, 40],
      brightness: 200,
      roomFault: false,
    };
  }
  if (cls === "room_incident") {
    return {
      title: lvl === "warning_2" ? "CLAW-NX URGENT ROOM INCIDENT" : "CLAW-NX ROOM INCIDENT",
      message: `${tempInfo} — room is hot while outside is cooler. [ev=${eventId} rev=${revision}]`,
      rgbColor: lvl === "warning_2" ? [255, 16, 16] : [255, 64, 16],
      brightness: 255,
      roomFault: true,
    };
  }
  return {
    title: lvl === "warning_2" ? "CLAW-NX URGENT HEAT ALERT" : "CLAW-NX HEAT ALERT",
    message: `${tempInfo} — outdoor context unavailable/stale. [ev=${eventId} rev=${revision}]`,
    rgbColor: lvl === "warning_2" ? [255, 16, 16] : [255, 96, 32],
    brightness: 255,
    roomFault: true,
  };
}

export function localDexFallback(level, classification) {
  const byLevel = LOCAL_DEX_DEFAULTS[level] || LOCAL_DEX_DEFAULTS.warning_1;
  return byLevel[classification] || byLevel.unknown;
}

const MAX_DISPATCHED_KEYS = 512;
const MAX_LOG_ENTRIES = 200;

function sanitizeNetworkError(err) {
  if (err?.name === "AbortError") {
    return "timeout";
  }
  const code = err?.cause?.code || err?.code;
  if (typeof code === "string" && /^[A-Z0-9_]{2,32}$/.test(code)) {
    return code;
  }
  return "network_error";
}

async function postJsonBounded(url, headers, bodyObj, timeoutMs) {
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), timeoutMs);
  timer.unref?.();
  try {
    const resp = await fetch(url, {
      method: "POST",
      headers: { "content-type": "application/json", ...headers },
      body: JSON.stringify(bodyObj),
      signal: controller.signal,
    });
    const ok = resp.ok;
    const status = resp.status;
    await resp.body?.cancel?.().catch(() => {});
    return { ok, status, error: ok ? null : `http_${status}` };
  } catch (err) {
    return { ok: false, status: 0, error: sanitizeNetworkError(err) };
  } finally {
    clearTimeout(timer);
  }
}

function formatLampLabel(entityId) {
  if (!entityId || entityId === "light.penny_s_lamp") return "Penny's lamp";
  return String(entityId)
    .replace(/^light\./, "")
    .replaceAll("_", " ")
    .trim();
}

export function createEscalationFromEnv(store, env = process.env, openclawContext = null) {
  const discordTarget = env.CLAWX_DISCORD_TARGET || null;
  const discordAccount = env.CLAWX_DISCORD_ACCOUNT || null;
  const discordWebhookUrl = env.CLAWX_DISCORD_WEBHOOK_URL || null;
  const haBaseUrl = env.CLAWX_HA_URL || null;
  const haToken = env.CLAWX_HA_TOKEN || env.HOME_ASSISTANT_KEY || null;
  const haEntityId = env.CLAWX_HA_LIGHT_ENTITY || "light.penny_s_lamp";
  const liveDelivery =
    env.CLAWX_ESCALATION_LIVE === "1" ||
    env.CLAWX_ESCALATION_LIVE === "true";
  const clearLampOnRecovery =
    env.CLAWX_CLEAR_LAMP_ON_RECOVERY === undefined
      ? true
      : env.CLAWX_CLEAR_LAMP_ON_RECOVERY !== "0" && env.CLAWX_CLEAR_LAMP_ON_RECOVERY !== "false";
  return new EscalationCoordinator({
    store,
    liveDelivery,
    discordTarget,
    discordAccount,
    discordWebhookUrl,
    haBaseUrl,
    haToken,
    haEntityId,
    clearLampOnRecovery,
    agentModel: env.CLAWX_AGENT_MODEL || null,
    agentUrl: env.CLAWX_AGENT_URL || "http://127.0.0.1:18789/v1/chat/completions",
    agentTimeoutMs: env.CLAWX_AGENT_TIMEOUT_MS ? Number(env.CLAWX_AGENT_TIMEOUT_MS) : 60000,
    openclawContext,
    enableGeneration: env.CLAWX_DEX_ENABLED === "1" || env.CLAWX_DEX_ENABLED === "true",
  });
}

export class EscalationCoordinator {
  constructor({
    store,
    liveDelivery = false,
    discordTarget = null,
    discordAccount = null,
    discordWebhookUrl = null,
    haBaseUrl = null,
    haToken = null,
    haEntityId = "light.penny_s_lamp",
    httpTimeoutMs = 2000,
    clearLampOnRecovery = true,
    agentModel = null,
    agentUrl = "http://127.0.0.1:18789/v1/chat/completions",
    agentTimeoutMs = 60000,
    enableGeneration = false,
    personalityDeadlineMs = 15000,
    generatePersonality = null,
    openclawContext = null,
    wallNowMs = () => Date.now(),
    deliverMock = null,
  } = {}) {
    this.store = store;
    this.liveDelivery = Boolean(liveDelivery);
    this.discordTarget = discordTarget || null;
    this.discordAccount = discordAccount || null;
    this.discordWebhookUrl = discordWebhookUrl;
    this.haBaseUrl = haBaseUrl ? haBaseUrl.replace(/\/+$/, "") : null;
    this.haToken = haToken;
    this.haEntityId = haEntityId;
    this.httpTimeoutMs = Math.max(100, Math.min(10000, httpTimeoutMs));
    this.clearLampOnRecovery = clearLampOnRecovery !== false;
    this.agentModel = agentModel ? String(agentModel).trim() : null;
    this.agentUrl = agentUrl || "http://127.0.0.1:18789/v1/chat/completions";
    this.agentTimeoutMs = Math.max(500, Math.min(120000, Number(agentTimeoutMs) || 60000));
    this.enableGeneration = Boolean(enableGeneration);
    this.personalityDeadlineMs = Math.max(500, Math.min(15000, personalityDeadlineMs));
    this.generatePersonality = typeof generatePersonality === "function" ? generatePersonality : null;
    this.openclawContext = openclawContext || null;
    this.wallNowMs = wallNowMs;
    this.deliverMock = typeof deliverMock === "function" ? deliverMock : null;

    this.dispatchedKeys = new Set();
    this.deliveries = [];
    this.clearLog = [];
    this.lampActiveByEscalation =
      typeof store?.getLampActiveByEscalation === "function" ? store.getLampActiveByEscalation() : false;
    this.lastEscalatedEventId = null;
    this._pendingTasks = new Set();
    this.personalityLog = [];
  }

  _setLampActive(active) {
    this.lampActiveByEscalation = Boolean(active);
    if (typeof this.store?.setLampActiveByEscalation === "function") {
      this.store.setLampActiveByEscalation(this.lampActiveByEscalation);
    }
  }

  async waitForPending() {
    await Promise.allSettled([...this._pendingTasks]);
  }

  _trackBackground(fn) {
    const p = Promise.resolve()
      .then(fn)
      .catch(() => {})
      .finally(() => {
        this._pendingTasks.delete(p);
      });
    this._pendingTasks.add(p);
  }

  _buildGatewayAgentHeaders(sessionKey) {
    const headers = {
      "content-type": "application/json",
      "x-openclaw-session-key": sessionKey,
    };
    const gw = this.openclawContext?.gatewayConfig?.gateway;
    if (
      gw?.auth?.mode === "trusted-proxy" &&
      Array.isArray(gw?.auth?.trustedProxy?.allowUsers) &&
      gw.auth.trustedProxy.allowUsers.length > 0
    ) {
      const userHeader = gw.auth.trustedProxy.userHeader || "x-forwarded-user";
      const forwardedFor =
        (Array.isArray(gw?.trustedProxies) && gw.trustedProxies.find((ip) => ip && ip !== "127.0.0.1")) ||
        "192.168.122.1";
      headers[userHeader] = gw.auth.trustedProxy.allowUsers[0];
      headers["x-forwarded-for"] = forwardedFor;
      headers["x-forwarded-proto"] = "https";
      headers["x-forwarded-host"] = `127.0.0.1:${Number(gw?.port) || 18789}`;
    } else if (gw?.auth?.token || gw?.auth?.password) {
      headers.authorization = `Bearer ${gw.auth.token || gw.auth.password}`;
    }
    return headers;
  }

  async _postAgentChatCompletion(sessionKey, promptText) {
    const controller = new AbortController();
    const timer = setTimeout(() => controller.abort(), this.agentTimeoutMs);
    timer.unref?.();
    try {
      const resp = await fetch(this.agentUrl, {
        method: "POST",
        headers: this._buildGatewayAgentHeaders(sessionKey),
        body: JSON.stringify({
          model: this.agentModel,
          messages: [{ role: "user", content: promptText }],
        }),
        signal: controller.signal,
      });
      const data = await resp.json().catch(() => null);
      const content = data?.choices?.[0]?.message?.content;
      const errorMsg = data?.error?.message ? sanitizeQuip(data.error.message) : null;
      return {
        ok: resp.ok,
        status: resp.status,
        run_id: data?.id || null,
        reply: typeof content === "string" ? sanitizeQuip(content) : null,
        error: resp.ok ? null : (errorMsg || `http_${resp.status}`),
      };
    } catch (err) {
      return {
        ok: false,
        status: 0,
        run_id: null,
        reply: null,
        error: sanitizeNetworkError(err),
      };
    } finally {
      clearTimeout(timer);
    }
  }

  _rememberKey(key) {
    this.dispatchedKeys.add(key);
    while (this.dispatchedKeys.size > MAX_DISPATCHED_KEYS) {
      const oldest = this.dispatchedKeys.values().next().value;
      this.dispatchedKeys.delete(oldest);
    }
  }

  _pushBounded(arr, entry) {
    arr.push(entry);
    if (arr.length > MAX_LOG_ENTRIES) {
      arr.splice(0, arr.length - MAX_LOG_ENTRIES);
    }
  }

  _isEscalationCommand(msg) {
    if (!msg || msg.kind !== "actuator_command") return false;
    const action = String(msg.action || "");
    const level = String(msg.params?.level || "");
    if (action.startsWith("escalate")) return true;
    if (action === "display_alert" && (level === "warning_2" || level === "warning_1_escalated")) {
      return true;
    }
    return false;
  }

  async _clearLampOnRecovery(triggerKind, eventId = null, revision = null) {
    this._setLampActive(false);
    const entry = {
      trigger: triggerKind,
      event_id: eventId,
      revision,
      recorded_at_ms: this.wallNowMs(),
      home_assistant: null,
    };
    if (!this.liveDelivery) {
      entry.home_assistant = {
        mode: "mock",
        action: "turn_off",
        entity_id: this.haEntityId,
        ok: true,
      };
      this._pushBounded(this.clearLog, entry);
      return { dispatched: false, cleared: true, reason: "lamp_cleared_on_recovery", record: entry };
    }
    if (this.agentModel) {
      const agentSlug = this.agentModel.split("/").pop() || "bernie";
      const clearSessionKey = `agent:${agentSlug}:claw-nx-clear-ev${eventId ?? 0}-rev${revision ?? 0}`;
      const haUrl = this.haBaseUrl || "http://192.168.1.178:8123";
      entry.agent = {
        mode: "live",
        model: this.agentModel,
        session_key: clearSessionKey,
        status: "pending",
        ok: null,
        http_status: null,
        run_id: null,
        reply: null,
        error: null,
      };
      entry.home_assistant = {
        mode: "delegated_to_agent",
        action: "turn_off",
        agent: this.agentModel,
        entity_id: this.haEntityId,
        ha_base_url: haUrl,
      };
      this._pushBounded(this.clearLog, entry);
      const prompt = [
        `QNX 8.0 deterministic room recovery cleared active incident ev=${eventId ?? 0} rev=${revision ?? 0} (trigger=${triggerKind}).`,
        `Use your configured Home Assistant tool or API access at ${haUrl} to call light.turn_off (POST ${haUrl}/api/services/light/turn_off) with {"entity_id":"${this.haEntityId}"}.`,
        `Do NOT send any Discord message on recovery.`,
        `Reply in one short line with the Home Assistant result or HTTP status code.`,
      ].join("\n");
      this._trackBackground(async () => {
        const res = await this._postAgentChatCompletion(clearSessionKey, prompt);
        entry.agent.status = res.ok ? "completed" : "failed";
        entry.agent.ok = res.ok;
        entry.agent.http_status = res.status;
        entry.agent.run_id = res.run_id;
        entry.agent.reply = res.reply;
        entry.agent.error = res.error;
        entry.agent.completed_at_ms = this.wallNowMs();
      });
      return {
        dispatched: false,
        cleared: true,
        mode: "agent_async",
        reason: "lamp_clear_delegated_to_agent",
        record: entry,
      };
    }
    if (this.haBaseUrl && this.haToken) {
      const haOff = await postJsonBounded(
        `${this.haBaseUrl}/api/services/light/turn_off`,
        { authorization: `Bearer ${this.haToken}` },
        { entity_id: this.haEntityId },
        this.httpTimeoutMs,
      );
      entry.home_assistant = {
        mode: "live",
        action: "turn_off",
        origin: "openclaw_escalation_clear",
        entity_id: this.haEntityId,
        ...haOff,
      };
    } else {
      entry.home_assistant = {
        mode: "live",
        action: "turn_off",
        ok: false,
        status: 0,
        error: "ha_unconfigured",
      };
    }
    this._pushBounded(this.clearLog, entry);
    return {
      dispatched: false,
      cleared: Boolean(entry.home_assistant.ok),
      reason: "lamp_cleared_on_recovery",
      record: entry,
    };
  }

  /**
   * Evaluates a freshly ingested protocol/v1 message and dispatches upstream Discord + HA
   * escalations ONLY if accepted, non-expired, non-duplicate, and not suppressed by a snapshot.
   */
  async handleIngest(msg, ingestResult, nowMonoMs = null) {
    if (!ingestResult || (ingestResult.status !== "accepted" && ingestResult.status !== "reconciled")) {
      return { dispatched: false, reason: ingestResult?.reason || "not_accepted" };
    }
    if (msg.kind === "state_snapshot") {
      if (this.clearLampOnRecovery && this.lampActiveByEscalation && msg.active_incident?.state === "normal") {
        return await this._clearLampOnRecovery(
          "state_snapshot",
          msg.active_incident?.event_id ?? 0,
          msg.active_incident?.revision ?? 0,
        );
      }
      /* Reconnect snapshots reconcile state and explicitly suppress obsolete urgent side effects. */
      return { dispatched: false, reason: "snapshot_reconciled_no_replay" };
    }
    if (msg.kind === "actuator_command" && msg.action === "clear_alert") {
      if (ingestResult.status === "accepted" && this.clearLampOnRecovery && this.lampActiveByEscalation) {
        return await this._clearLampOnRecovery("clear_alert", msg.event_id, msg.revision);
      }
      return { dispatched: false, reason: "non_escalation_message" };
    }
    if (!this._isEscalationCommand(msg)) {
      return { dispatched: false, reason: "non_escalation_message" };
    }

    const state = this.store.getRoomState(nowMonoMs);
    const active = state.active_incident;
    if (!active || active.state === "normal" || active.event_id !== msg.event_id) {
      return { dispatched: false, reason: "incident_inactive_or_superseded" };
    }
    if (typeof active.revision === "number" && msg.revision < active.revision) {
      return { dispatched: false, reason: "stale_revision" };
    }

    const level = msg.params?.level || active.state;
    const bootId = typeof this.store.getCurrentBootId === "function" ? this.store.getCurrentBootId() : "default";
    /* Dedupe by (boot, event_id, revision, level) — independent of per-device idempotency_key —
     * so multi-Buoy display_alert + escalate_upstream for one WARNING_2 fires strictly once. */
    const dedupeKey = `${bootId}:${msg.event_id}:${msg.revision}:${level}`;
    if (
      this.dispatchedKeys.has(dedupeKey) ||
      (typeof this.store.hasEscalationDispatched === "function" && this.store.hasEscalationDispatched(dedupeKey))
    ) {
      this._rememberKey(dedupeKey);
      return { dispatched: false, reason: "already_dispatched" };
    }

    this._rememberKey(dedupeKey);
    if (typeof this.store.recordEscalationDispatched === "function") {
      this.store.recordEscalationDispatched({
        dedupeKey,
        eventId: msg.event_id,
        revision: msg.revision,
        level,
      });
    }

    const classification = msg.params?.classification || active.classification || "unknown";
    const indoorTempC = state.indoor_sensors?.[0]?.readings?.temp_c ?? null;
    const outdoorTempC =
      state.outdoor_context?.status === "fresh" ? (state.outdoor_context?.readings?.temp_c ?? null) : null;

    const copy = buildEscalationCopy({
      eventId: msg.event_id,
      revision: msg.revision,
      level,
      classification,
      indoorTempC,
      outdoorTempC,
    });

    const discordPayload = { content: `**${copy.title}**\n${copy.message}` };
    /* OpenClaw escalation adds Hue 'breathe' effect so it is visually & semantically
     * distinct from QNX's immediate local ha_local solid alert state. */
    const haPayload = {
      entity_id: this.haEntityId,
      rgb_color: copy.rgbColor,
      brightness: copy.brightness,
      effect: "breathe",
    };

    const outcomes = { discord: null, home_assistant: null };

    if (!this.liveDelivery) {
      outcomes.discord = {
        mode: "mock",
        transport: this.discordTarget ? "openclaw_channel_outbound" : "mock",
        target: this.discordTarget || null,
        ok: true,
        payload: discordPayload,
      };
      outcomes.home_assistant = {
        mode: "mock",
        origin: "openclaw_escalation",
        ok: true,
        entity_id: this.haEntityId,
        payload: haPayload,
      };
      if (this.deliverMock) {
        this.deliverMock({ copy, discordPayload, haPayload, eventId: msg.event_id, revision: msg.revision });
      }
    } else if (this.agentModel) {
      this._setLampActive(true);
      this.lastEscalatedEventId = msg.event_id;
      const agentSlug = this.agentModel.split("/").pop() || "bernie";
      const sessionKey = `agent:${agentSlug}:claw-nx-ev${msg.event_id}-rev${msg.revision}`;
      const haUrl = this.haBaseUrl || "http://192.168.1.178:8123";
      const acct = this.discordAccount || "bernie";
      const target = this.discordTarget || "";
      const lampLabel = formatLampLabel(this.haEntityId);
      const agentOutcome = {
        mode: "live",
        model: this.agentModel,
        session_key: sessionKey,
        status: "pending",
        ok: null,
        http_status: null,
        run_id: null,
        reply: null,
        error: null,
      };
      const record = {
        event_id: msg.event_id,
        revision: msg.revision,
        level,
        classification,
        room_fault: copy.roomFault,
        recorded_at_ms: this.wallNowMs(),
        outcomes: {
          agent: agentOutcome,
          discord: {
            mode: "delegated_to_agent",
            agent: this.agentModel,
            account: acct,
            target: target || null,
          },
          home_assistant: {
            mode: "delegated_to_agent",
            agent: this.agentModel,
            entity_id: this.haEntityId,
            ha_base_url: haUrl,
          },
        },
      };
      this._pushBounded(this.deliveries, record);
      const haBody = JSON.stringify(haPayload);
      const colorWord = copy.roomFault ? "red" : "amber";
      const prompt = [
        `QNX 8.0 (CLOCK_MONOTONIC deadline) deterministically triggered an upstream escalation: ev=${msg.event_id} rev=${msg.revision} level=${level} classification=${classification}.`,
        `Title: ${copy.title}`,
        `Details: ${copy.message}`,
        `Execute BOTH deterministic side effects right now (do not ask for confirmation):`,
        `1) Send one concise alert message via Discord message tool using account "${acct}" and target "${target}" reporting ${copy.title}: ${copy.message} (noting ${lampLabel} is flashing ${colorWord} 3 times).`,
        `2) Use your configured Home Assistant tool or API access at ${haUrl} on ${this.haEntityId}: ensure the lamp is ON, set color to ${colorWord} (${haBody}), and flash it 3 times (3 visible red/amber pulses or blink calls, ~0.8s apart), leaving the lamp ON afterward (do NOT turn it off).`,
        `Reply in one short line containing the exact Discord message_id and Home Assistant result/HTTP status code.`,
      ].join("\n");
      this._trackBackground(async () => {
        const res = await this._postAgentChatCompletion(sessionKey, prompt);
        agentOutcome.status = res.ok ? "completed" : "failed";
        agentOutcome.ok = res.ok;
        agentOutcome.http_status = res.status;
        agentOutcome.run_id = res.run_id;
        agentOutcome.reply = res.reply;
        agentOutcome.error = res.error;
        agentOutcome.completed_at_ms = this.wallNowMs();
      });
      return { dispatched: true, mode: "agent_async", record };
    } else {
      const sendDiscord = async () => {
        if (this.openclawContext?.sendDurableMessageBatch && this.discordTarget && this.openclawContext?.gatewayConfig) {
          try {
            const res = await this.openclawContext.sendDurableMessageBatch({
              cfg: this.openclawContext.gatewayConfig,
              channel: "discord",
              to: this.discordTarget,
              ...(this.discordAccount ? { accountId: this.discordAccount } : {}),
              payloads: [{ text: discordPayload.content }],
              deliveryIntentId: `claw-nx:escalation:${dedupeKey}`,
            });
            return {
              transport: "openclaw_channel_outbound",
              target: this.discordTarget,
              ok: res?.status === "sent",
              status: res?.status || "unknown",
              message_ids: res?.receipt?.platformMessageIds || [],
              error: res?.status === "sent" ? null : String(res?.reason || res?.status || "openclaw_send_failed"),
            };
          } catch (err) {
            return {
              transport: "openclaw_channel_outbound",
              target: this.discordTarget,
              ok: false,
              status: 0,
              error: sanitizeNetworkError(err),
            };
          }
        }
        if (this.discordWebhookUrl) {
          const r = await postJsonBounded(this.discordWebhookUrl, {}, discordPayload, this.httpTimeoutMs);
          return { transport: "direct_webhook_fallback", ...r };
        }
        return { transport: "none", ok: false, status: 0, error: "discord_unconfigured" };
      };

      const [discordRes, haRes] = await Promise.all([
        sendDiscord(),
        this.haBaseUrl && this.haToken
          ? postJsonBounded(
              `${this.haBaseUrl}/api/services/light/turn_on`,
              { authorization: `Bearer ${this.haToken}` },
              haPayload,
              this.httpTimeoutMs,
            )
          : Promise.resolve({ ok: false, status: 0, error: "ha_unconfigured" }),
      ]);
      outcomes.discord = { mode: "live", ...discordRes };
      outcomes.home_assistant = { mode: "live", origin: "openclaw_escalation", entity_id: this.haEntityId, ...haRes };
    }

    if (!this.liveDelivery || outcomes.home_assistant?.ok) {
      this._setLampActive(true);
    }
    const record = {
      event_id: msg.event_id,
      revision: msg.revision,
      level,
      classification,
      room_fault: copy.roomFault,
      recorded_at_ms: this.wallNowMs(),
      outcomes,
    };
    this._pushBounded(this.deliveries, record);
    return { dispatched: true, record };
  }

  /**
   * Produces a bounded Lobster Dex personality line for an active incident.
   * Routine operation (enableGeneration=false) is token-free and returns immediately.
   * Fresh generation enforces personalityDeadlineMs and re-verifies (event_id, revision, active)
   * so late output can never overwrite severity or recovery.
   */
  async resolvePersonality({ eventId, revision, level, classification, nowMonoMs = null }) {
    const fallback = localDexFallback(level, classification);
    if (!this.enableGeneration || !this.generatePersonality) {
      const entry = {
        event_id: eventId,
        revision,
        source: "local_default",
        tokens_used: 0,
        accepted: true,
        text: fallback,
      };
      this._pushBounded(this.personalityLog, entry);
      return entry;
    }

    const startedMs = this.wallNowMs();
    const expiresMs = startedMs + this.personalityDeadlineMs;
    const abortController = new AbortController();
    let candidate = null;
    let timedOut = false;

    let timerId = null;
    try {
      /* Attach .catch(() => null) before racing so post-timeout rejections never crash Node.js. */
      const genPromise = Promise.resolve()
        .then(() =>
          this.generatePersonality({
            eventId,
            revision,
            level,
            classification,
            deadlineMs: this.personalityDeadlineMs,
            signal: abortController.signal,
          }),
        )
        .catch(() => null);
      const timeoutPromise = new Promise((resolve) => {
        timerId = setTimeout(() => {
          timedOut = true;
          abortController.abort();
          resolve(null);
        }, this.personalityDeadlineMs);
        timerId.unref?.();
      });
      candidate = await Promise.race([genPromise, timeoutPromise]);
    } finally {
      if (timerId !== null) {
        clearTimeout(timerId);
      }
    }

    const finishedMs = this.wallNowMs();

    /* Always re-verify authoritative incident state first — even on timeout — so cleared or
     * superseded incidents return text: null instead of stale fallback copy. */
    const latest = this.store.getRoomState(nowMonoMs).active_incident;
    if (!latest || latest.state === "normal") {
      const entry = {
        event_id: eventId,
        revision,
        source: "rejected",
        accepted: false,
        reason: "incident_cleared",
        text: null,
      };
      this._pushBounded(this.personalityLog, entry);
      return entry;
    }
    if (latest.event_id !== eventId || latest.revision !== revision) {
      const entry = {
        event_id: eventId,
        revision,
        source: "rejected",
        accepted: false,
        reason: "stale_revision",
        text: null,
      };
      this._pushBounded(this.personalityLog, entry);
      return entry;
    }

    if (timedOut || finishedMs > expiresMs) {
      const entry = {
        event_id: eventId,
        revision,
        source: "local_default",
        accepted: false,
        reason: "personality_deadline_expired",
        text: fallback,
      };
      this._pushBounded(this.personalityLog, entry);
      return entry;
    }

    const cleaned = sanitizeQuip(typeof candidate === "string" ? candidate : candidate?.text);
    if (!cleaned) {
      const entry = {
        event_id: eventId,
        revision,
        source: "local_default",
        accepted: true,
        reason: "empty_generation_fallback",
        text: fallback,
      };
      this._pushBounded(this.personalityLog, entry);
      return entry;
    }

    const entry = {
      event_id: eventId,
      revision,
      source: "generated",
      accepted: true,
      elapsed_ms: finishedMs - startedMs,
      text: cleaned,
    };
    this._pushBounded(this.personalityLog, entry);
    return entry;
  }

  getDeliveries() {
    return this.deliveries.slice();
  }

  getClears() {
    return this.clearLog.slice();
  }
}
