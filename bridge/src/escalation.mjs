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

async function postJsonBounded(url, headers, bodyObj, timeoutMs) {
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), timeoutMs);
  try {
    const resp = await fetch(url, {
      method: "POST",
      headers: { "content-type": "application/json", ...headers },
      body: JSON.stringify(bodyObj),
      signal: controller.signal,
    });
    return { ok: resp.ok, status: resp.status, error: resp.ok ? null : `http_${resp.status}` };
  } catch (err) {
    return { ok: false, status: 0, error: err?.name === "AbortError" ? "timeout" : err?.message || "network_error" };
  } finally {
    clearTimeout(timer);
  }
}

export class EscalationCoordinator {
  constructor({
    store,
    liveDelivery = false,
    discordWebhookUrl = null,
    haBaseUrl = null,
    haToken = null,
    haEntityId = "light.penny_lamp",
    httpTimeoutMs = 2000,
    enableGeneration = false,
    personalityDeadlineMs = 15000,
    generatePersonality = null,
    wallNowMs = () => Date.now(),
    deliverMock = null,
  } = {}) {
    this.store = store;
    this.liveDelivery = Boolean(liveDelivery);
    this.discordWebhookUrl = discordWebhookUrl;
    this.haBaseUrl = haBaseUrl ? haBaseUrl.replace(/\/+$/, "") : null;
    this.haToken = haToken;
    this.haEntityId = haEntityId;
    this.httpTimeoutMs = Math.max(100, Math.min(10000, httpTimeoutMs));
    this.enableGeneration = Boolean(enableGeneration);
    this.personalityDeadlineMs = Math.max(500, Math.min(15000, personalityDeadlineMs));
    this.generatePersonality = typeof generatePersonality === "function" ? generatePersonality : null;
    this.wallNowMs = wallNowMs;
    this.deliverMock = typeof deliverMock === "function" ? deliverMock : null;

    this.dispatchedKeys = new Set();
    this.deliveries = [];
    this.personalityLog = [];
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

  /**
   * Evaluates a freshly ingested protocol/v1 message and dispatches upstream Discord + HA
   * escalations ONLY if accepted, non-expired, non-duplicate, and not suppressed by a snapshot.
   */
  async handleIngest(msg, ingestResult, nowMonoMs = null) {
    if (!ingestResult || ingestResult.status !== "accepted") {
      return { dispatched: false, reason: ingestResult?.reason || "not_accepted" };
    }
    if (msg.kind === "state_snapshot") {
      /* Reconnect snapshots reconcile state and explicitly suppress obsolete urgent side effects. */
      return { dispatched: false, reason: "snapshot_reconciled_no_replay" };
    }
    if (!this._isEscalationCommand(msg)) {
      return { dispatched: false, reason: "non_escalation_message" };
    }

    const dedupeKey = `${msg.event_id}:${msg.revision}:${msg.idempotency_key || msg.command_id}`;
    if (this.dispatchedKeys.has(dedupeKey)) {
      return { dispatched: false, reason: "already_dispatched" };
    }

    const state = this.store.getRoomState(nowMonoMs);
    const active = state.active_incident;
    if (!active || active.state === "normal" || active.event_id !== msg.event_id) {
      return { dispatched: false, reason: "incident_inactive_or_superseded" };
    }

    this.dispatchedKeys.add(dedupeKey);

    const level = msg.params?.level || active.state;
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
    const haPayload = {
      entity_id: this.haEntityId,
      rgb_color: copy.rgbColor,
      brightness: copy.brightness,
    };

    const outcomes = { discord: null, home_assistant: null };

    if (!this.liveDelivery) {
      outcomes.discord = { mode: "mock", ok: true, payload: discordPayload };
      outcomes.home_assistant = { mode: "mock", ok: true, entity_id: this.haEntityId, payload: haPayload };
      if (this.deliverMock) {
        this.deliverMock({ copy, discordPayload, haPayload, eventId: msg.event_id, revision: msg.revision });
      }
    } else {
      const [discordRes, haRes] = await Promise.all([
        this.discordWebhookUrl
          ? postJsonBounded(this.discordWebhookUrl, {}, discordPayload, this.httpTimeoutMs)
          : Promise.resolve({ ok: false, status: 0, error: "discord_unconfigured" }),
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
      outcomes.home_assistant = { mode: "live", entity_id: this.haEntityId, ...haRes };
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
    this.deliveries.push(record);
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
      this.personalityLog.push(entry);
      return entry;
    }

    const startedMs = this.wallNowMs();
    const expiresMs = startedMs + this.personalityDeadlineMs;
    let candidate = null;
    let timedOut = false;

    let timerId = null;
    try {
      const genPromise = Promise.resolve(
        this.generatePersonality({
          eventId,
          revision,
          level,
          classification,
          deadlineMs: this.personalityDeadlineMs,
        }),
      );
      const timeoutPromise = new Promise((resolve) => {
        timerId = setTimeout(() => {
          timedOut = true;
          resolve(null);
        }, this.personalityDeadlineMs);
        timerId.unref?.();
      });
      candidate = await Promise.race([genPromise, timeoutPromise]);
    } catch {
      candidate = null;
    } finally {
      if (timerId !== null) {
        clearTimeout(timerId);
      }
    }

    const finishedMs = this.wallNowMs();
    if (timedOut || finishedMs > expiresMs) {
      const entry = {
        event_id: eventId,
        revision,
        source: "local_default",
        accepted: false,
        reason: "personality_deadline_expired",
        text: fallback,
      };
      this.personalityLog.push(entry);
      return entry;
    }

    /* Re-verify authoritative incident state before accepting generated text. */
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
      this.personalityLog.push(entry);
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
      this.personalityLog.push(entry);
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
      this.personalityLog.push(entry);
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
    this.personalityLog.push(entry);
    return entry;
  }

  getDeliveries() {
    return this.deliveries.slice();
  }
}
