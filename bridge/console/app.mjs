import { officeSensor, dexMoodForState, renderDexSvg } from "./dex.mjs";

/* Pure projection helpers: console never computes alert rules or thresholds. */

export function formatClassification(cls) {
  switch (cls) {
    case "room_incident":
      return { text: "[ROOM INCIDENT]", tone: "crit", detail: "Indoor hot while outdoor is cooler" };
    case "weather":
      return { text: "[WEATHER — NOT ROOM FAULT]", tone: "warn", detail: "Indoor minus outdoor below margin" };
    case "unknown":
      return { text: "[UNKNOWN OUTDOOR CONTEXT]", tone: "warn", detail: "Outdoor missing/stale; indoor rule unchanged" };
    default:
      return { text: "[NONE]", tone: "muted", detail: "No active heat classification" };
  }
}

export function formatFreshness(freshness, isOutdoor = false) {
  if (freshness === "fresh") {
    return { text: "[FRESH]", tone: "ok" };
  }
  if (freshness === "stale") {
    return {
      text: isOutdoor ? "[STALE — UNKNOWN CONTEXT, NEVER COOLING]" : "[STALE — NEVER COOLING]",
      tone: "warn",
    };
  }
  if (freshness === "missing") {
    return { text: "[MISSING — UNKNOWN CONTEXT, NEVER COOLING]", tone: "warn" };
  }
  if (freshness === "unavailable") {
    return { text: "[UNAVAILABLE — NEVER COOLING]", tone: "crit" };
  }
  return { text: "[UNKNOWN]", tone: "muted" };
}

export function formatAgeShort(ageSeconds) {
  if (typeof ageSeconds !== "number" || !Number.isFinite(ageSeconds) || ageSeconds < 0) {
    return "no sample";
  }
  if (ageSeconds < 60) return `${ageSeconds.toFixed(1)}s ago`;
  if (ageSeconds < 3600) return `${Math.round(ageSeconds / 60)}m ago`;
  if (ageSeconds < 86400) return `${(ageSeconds / 3600).toFixed(1)}h ago`;
  return `${(ageSeconds / 86400).toFixed(1)}d ago`;
}

export function formatLampLabel(entityId) {
  if (!entityId || entityId === "light.penny_s_lamp") return "PENNY'S LAMP";
  return String(entityId).replace(/^light\./, "").replaceAll("_", " ").toUpperCase();
}

export function formatCountdown(incident, refMonoMs = null, connected = true) {
  if (!connected) {
    return "UNKNOWN (ADAPTER DISCONNECTED)";
  }
  if (!incident) {
    return "NONE";
  }
  if (incident.acked) {
    return "CANCELLED (ACKED)";
  }
  let remainingMs = null;
  if (Number.isInteger(refMonoMs) && Number.isInteger(incident.ack_deadline_mono_ms)) {
    remainingMs = incident.ack_deadline_mono_ms - refMonoMs;
  } else if (typeof incident.ack_remaining_ms === "number" && Number.isFinite(incident.ack_remaining_ms)) {
    remainingMs = incident.ack_remaining_ms;
  } else {
    return "NONE";
  }
  if (remainingMs <= 0) {
    return "0.0s (EXPIRED)";
  }
  const deadlineTag = Number.isInteger(incident.ack_deadline_mono_ms)
    ? ` (deadline ${incident.ack_deadline_mono_ms}ms)`
    : "";
  return `${(remainingMs / 1000).toFixed(1)}s remaining${deadlineTag}`;
}

export function buildViewModel({
  connected,
  state,
  inventory,
  history,
  escalations = null,
  refMonoMs = null,
  error = null,
}) {
  const inc = state?.active_incident || null;
  const current = connected && officeSensor(state?.indoor_sensors)?.freshness === "fresh";
  const mood = dexMoodForState(state, connected);
  const cls = formatClassification(inc ? inc.classification : state?.heat_classification);
  const outdoor = state?.outdoor_context || {
    entity_id: "outdoor.halifax.downtown",
    locality: "wan",
    status: "missing",
    counts_as_cooling: false,
    readings: null,
  };
  const resp = state?.response_status || { local_receipt: null, upstream_escalation: null };
  const escDeliveries = escalations?.deliveries || [];
  const escClears = escalations?.clears || [];
  const latestDelivery = escDeliveries.length ? escDeliveries[escDeliveries.length - 1] : null;
  const latestClear = escClears.length ? escClears[escClears.length - 1] : null;
  const escConfig = escalations?.config || null;

  return {
    connected,
    current,
    error,
    mood,
    serverUtc: state?.server_utc || null,
    dexSvg: renderDexSvg(mood),
    statuses: {
      adapter: connected
        ? { text: "ADAPTER: [CONNECTED]", tone: "ok" }
        : { text: "ADAPTER: [DISCONNECTED — RECONNECTING]", tone: "crit" },
      qnx: current
        ? { text: "QNX INPUT: [FRESH]", tone: "ok" }
        : connected ? { text: "QNX INPUT: [NO FRESH OFFICE DATA]", tone: "warn" }
        : { text: "QNX LOCAL CONTROL: [UNKNOWN — ADAPTER UNREACHABLE]", tone: "warn" },
      openclaw: { text: "OPENCLAW CONSOLE: [PROJECTION ONLY]", tone: "muted" },
    },
    incident: {
      stateLabel: !connected
        ? "[UNKNOWN — ADAPTER DISCONNECTED]"
        : inc
          ? `[${String(inc.state).toUpperCase()}]`
          : current ? "[NORMAL]" : "[UNKNOWN]",
      tone: !connected || (!current && !inc)
        ? "warn"
        : !inc || inc.state === "normal"
          ? "ok"
          : inc.state === "warning_2" || inc.state === "warning_1_escalated"
            ? "crit"
            : "warn",
      classification: cls,
      ackLabel: inc ? (inc.acked ? "[ACKED]" : "[UNACKNOWLEDGED]") : "[N/A]",
      countdown: formatCountdown(inc, refMonoMs, connected),
      localResponse: resp.local_receipt ? resp.local_receipt.summary : "NONE",
      upstreamResponse: resp.upstream_escalation ? resp.upstream_escalation.summary : "NONE",
      raw: inc,
      reconcile: state?.reconcile || null,
    },
    escalation: {
      agentModel: !connected || !escConfig ? "Unknown"
        : !escConfig.live_delivery ? "Simulation"
        : escConfig.agent_model === "openclaw/bernie" && (!escConfig.discord_account || escConfig.discord_account === "bernie")
          ? "openclaw/bernie" : "Blocked — Bernie route required",
      haEntityId: escConfig?.ha_entity_id || "light.penny_s_lamp",
      lampLabel: formatLampLabel(escConfig?.ha_entity_id || "light.penny_s_lamp"),
      lampActive: Boolean(escConfig?.lamp_active),
      latestDelivery,
      latestClear,
    },
    indoorSensors: (state?.indoor_sensors || []).map((s) => ({
      ...s,
      ageLabel: formatAgeShort(s.age_seconds),
      badge: formatFreshness(s.freshness, false),
    })),
    outdoor: {
      ...outdoor,
      ageLabel: formatAgeShort(outdoor.age_seconds),
      badge: formatFreshness(outdoor.status, true),
    },
    devices: (inventory || []).map((d) => ({
      ...d,
      ageLabel: formatAgeShort(d.age_seconds),
      badge: formatFreshness(d.freshness, d.locality === "wan"),
    })),
    timeline: [...(history || [])].reverse(),
  };
}

export function escapeHtml(value) {
  return String(value ?? "")
    .replaceAll("&", "&amp;")
    .replaceAll("<", "&lt;")
    .replaceAll(">", "&gt;")
    .replaceAll('"', "&quot;")
    .replaceAll("'", "&#39;");
}

export function renderSummaryRibbon(vm) {
  const dht = officeSensor(vm.indoorSensors);
  const out = vm.outdoor;
  const inc = vm.incident.raw;
  const esc = vm.escalation;

  const indoorVal = dht?.readings?.temp_c !== undefined ? `${dht.readings.temp_c}°C · ${dht.readings.humidity_pct ?? "--"}% RH` : "NO SAMPLE";
  const indoorTone = !dht || dht.freshness !== "fresh" ? "tone-warn" : vm.incident.tone === "crit" ? "tone-crit" : "tone-ok";

  const outVal = out?.readings?.temp_c !== undefined ? `${out.readings.temp_c}°C` : "MISSING";
  const outTone = out?.status === "fresh" ? "tone-ok" : "tone-warn";

  const incTone = vm.incident.tone === "crit" ? "tone-crit" : vm.incident.tone === "warn" ? "tone-warn" : "tone-ok";
  const incSub = inc ? `ev=${inc.event_id} rev=${inc.revision} · ${vm.incident.ackLabel}` : vm.current ? "No active room alert" : "No current projection";

  const agentStatus = esc.latestDelivery?.outcomes?.agent?.status;
  const escVal = !vm.connected ? "STATUS UNKNOWN"
    : agentStatus === "failed" ? "LAST AGENT RUN FAILED"
    : agentStatus === "pending" ? "AGENT RUN PENDING"
    : agentStatus === "completed" ? "LAST AGENT RUN COMPLETE"
    : esc.lampActive ? "LAMP REQUEST RECORDED"
    : "NO RECENT RUN";
  const escTone = !vm.connected || agentStatus === "failed" ? "tone-warn" : "tone-cyan";

  return [
    `<div class="kpi-tile ${indoorTone}">
      <span class="kpi-label">OFFICE SENSOR (LOCAL LAN)</span>
      <span class="kpi-value">${escapeHtml(indoorVal)}</span>
      <span class="kpi-sub">${escapeHtml((dht?.freshness || "missing").toUpperCase())} · ${escapeHtml(dht?.ageLabel || "no sample")}</span>
    </div>`,
    `<div class="kpi-tile ${outTone}">
      <span class="kpi-label">OUTDOOR CONTEXT (DOWNTOWN HALIFAX)</span>
      <span class="kpi-value">${escapeHtml(outVal)}</span>
      <span class="kpi-sub">${escapeHtml(String(out?.status || "missing").toUpperCase())} · ${escapeHtml(out?.ageLabel || "no sample")}</span>
    </div>`,
    `<div class="kpi-tile ${incTone}">
      <span class="kpi-label">QNX /dev/clawx AUTHORITY</span>
      <span class="kpi-value">${escapeHtml(vm.incident.stateLabel)} · ${escapeHtml(vm.incident.classification.text)}</span>
      <span class="kpi-sub">${escapeHtml(incSub)}</span>
    </div>`,
    `<div class="kpi-tile ${escTone}">
      <span class="kpi-label">OPENCLAW ESCALATION (${escapeHtml(esc.agentModel)})</span>
      <span class="kpi-value">${escapeHtml(escVal)}</span>
      <span class="kpi-sub">TARGETS: DISCORD + HA ${escapeHtml(esc.haEntityId)}</span>
    </div>`,
  ].join("");
}

export function renderFlowchartSvg(vm) {
  const inc = vm.incident.raw;
  const st = inc?.state || "normal";
  const cls = inc?.classification || "none";
  const isAcked = Boolean(inc?.acked);
  const isEscalated = st === "warning_1_escalated" || st === "warning_2";
  const isHot = st === "warning_1" || isEscalated;
  const isRoomFault = isHot && cls === "room_incident";
  const isWeather = isHot && cls === "weather";
  const isUnknownOut = isHot && cls === "unknown";

  const dht = officeSensor(vm.indoorSensors);
  const buoy = vm.indoorSensors.find((s) => s.entity_id.includes("buoy"));
  const out = vm.outdoor;
  const esc = vm.escalation;

  const dhtTemp = dht?.readings?.temp_c !== undefined ? `${dht.readings.temp_c}°C` : "--°C";
  const dhtHum = dht?.readings?.humidity_pct !== undefined ? `${dht.readings.humidity_pct}% RH` : "NO DATA";
  const dhtFresh = vm.current;

  const buoyTemp = buoy?.readings?.temp_c !== undefined ? `${buoy.readings.temp_c}°C` : "--°C";
  const buoyHum = buoy?.readings?.humidity_pct !== undefined ? `${buoy.readings.humidity_pct}% RH` : "TOUCH NODE";
  const buoyFresh = vm.connected && buoy?.freshness === "fresh";

  const outTemp = out?.readings?.temp_c !== undefined ? `${out.readings.temp_c}°C` : "--°C";
  const outStatus = String(out?.status || "missing").toUpperCase();
  const outFresh = vm.connected && out?.status === "fresh";

  const shortTimer = (!vm.current && !inc) || !vm.connected
    ? "QNX UNKNOWN"
    : !inc
      ? "IDLE"
      : isAcked
        ? "ACK CANCELLED"
        : String(vm.incident.countdown).split(" (")[0];

  /* Only highlight sensor boxes red when fresh AND hot; stale/unavailable stays clearly amber/muted. */
  const bDht = !dhtFresh ? "f-box f-box-warn" : isHot ? "f-box f-box-crit" : "f-box f-box-ok";
  const bBuoyIn = !buoyFresh ? "f-box f-box-warn" : isHot ? "f-box f-box-crit" : "f-box f-box-ok";
  const bOut = !outFresh ? "f-box f-box-warn" : isWeather ? "f-box f-box-warn" : "f-box f-box-ok";

  const wIndoor = isHot ? "wire wire-on-crit" : dhtFresh ? "wire wire-on-ok" : "wire wire-dashed";
  const wOutdoor = outFresh ? (isWeather ? "wire wire-dashed wire-on-warn" : "wire wire-dashed wire-on-ok") : "wire wire-dashed";
  const wRoomGate = isRoomFault || isUnknownOut ? "wire wire-on-crit" : "wire";
  const wWeatherGate = isWeather ? "wire wire-on-warn" : "wire";
  const wBuoyOut = !vm.current ? "wire wire-dashed" : isHot ? (isAcked ? "wire wire-on-ok" : "wire wire-on-crit") : "wire wire-on-ok";
  const wAckBack = isAcked ? "wire wire-on-ok" : "wire wire-dashed";
  const wOutbox = !vm.current ? "wire wire-dashed wire-on-warn" : isEscalated ? "wire wire-on-crit" : "wire wire-on-cyan";
  const wAgent = !vm.connected ? "wire wire-dashed" : isEscalated ? "wire wire-on-crit" : "wire wire-on-cyan";

  const bGate1 = !vm.current && !isHot ? "f-box f-box-warn" : isHot ? "f-box f-box-crit" : "f-box f-box-ok";
  const bGateRoom = isRoomFault || isUnknownOut ? "f-box f-box-crit" : "f-box";
  const bGateWeather = isWeather ? "f-box f-box-warn" : "f-box";
  const bGateTimer = isEscalated ? "f-box f-box-crit" : isAcked ? "f-box f-box-ok" : isHot ? "f-box f-box-warn" : "f-box";

  const bStateBox = !vm.current && !isHot ? "f-box f-box-warn" : isEscalated ? "f-box f-box-crit" : isHot ? (isAcked ? "f-box f-box-ok" : "f-box f-box-warn") : "f-box f-box-ok";
  const bActBuoy = !vm.current && !isHot ? "f-box f-box-warn" : isHot ? (isAcked ? "f-box f-box-ok" : "f-box f-box-crit") : "f-box f-box-ok";
  const bOutbox = !vm.current ? "f-box f-box-warn" : isEscalated ? "f-box f-box-crit" : "f-box f-box-ok";
  const bOpenClaw = !vm.connected ? "f-box f-box-warn" : isEscalated ? "f-box f-box-crit" : "f-box f-box-cyan";

  const agentOutcome = esc.latestDelivery?.outcomes?.agent;
  const ocHeadline = !vm.connected
    ? "ADAPTER UNREACHABLE"
    : agentOutcome?.status === "pending"
      ? "WAKING BERNIE..."
      : agentOutcome?.status === "failed"
        ? `BERNIE ERR: ${String(agentOutcome.error || "FAIL").slice(0, 16)}`
        : isEscalated || esc.lampActive
          ? `TARGET: ${esc.lampLabel}`
          : "STANDBY · GROUNDED TOOLS";
  const ocSub = !vm.connected
    ? "CHECK BUOY AND /dev/clawx"
    : esc.lampActive
      ? `REQUEST ≠ DEVICE RECEIPT`
      : "WAKES ONLY ON QNX ESCALATION";

  const innerDex = vm.dexSvg.replace(/^<svg[^>]*>/, "").replace(/<\/svg>$/, "");

  return `
  <svg class="flow-svg" viewBox="0 0 1180 490" role="img" aria-label="QNX 8.0 Deterministic Plane and OpenClaw Escalation Flowchart">
    <!-- PLANE BACKDROPS -->
    <rect x="8" y="8" width="858" height="472" rx="8" class="plane-qnx" />
    <text x="20" y="25" class="plane-label-qnx">QNX 8.0 DETERMINISTIC RTOS PLANE (PRIO 14r &gt; 10r &gt; 9r · ZERO LLM TOKENS · SURVIVES OUTAGES)</text>

    <rect x="880" y="205" width="292" height="275" rx="8" class="plane-openclaw" />
    <text x="894" y="224" class="plane-label-oc">OPENCLAW AGENT PLANE (ASYNC)</text>

    <!-- COLUMN HEADERS -->
    <text x="22" y="47" class="f-col-hdr">1. SENSORS (PRIO 10r)</text>
    <text x="266" y="47" class="f-col-hdr">2. RULE GATES (PRIO 14r)</text>
    <text x="546" y="47" class="f-col-hdr">3. /dev/clawx &amp; TIMER</text>
    <text x="894" y="47" class="f-col-hdr">4. LOCAL BUOY &amp; UPSTREAM</text>

    <!-- WIRES -->
    <path d="M 222 106 L 244 106 L 244 128 L 266 128" class="${wIndoor}" />
    <path d="M 222 226 L 244 226 L 244 148 L 266 148" class="${wIndoor}" />
    <path d="M 222 366 L 244 366 L 244 260 L 266 260" class="${wOutdoor}" />
    <path d="M 222 366 L 244 366 L 244 378 L 266 378" class="${wOutdoor}" />

    <path d="M 380 176 L 380 212" class="${wIndoor}" />
    <path d="M 380 294 L 380 330" class="${wWeatherGate}" />

    <path d="M 498 252 L 522 252 L 522 150 L 546 150" class="${wRoomGate}" />
    <path d="M 498 372 L 532 372 L 532 180 L 546 180" class="${wWeatherGate}" />

    <path d="M 696 250 L 696 294" class="${isHot ? "wire wire-on-warn" : "wire"}" />

    <!-- Central State -> Local Office Buoy -->
    <path d="M 846 124 L 894 124" class="${wBuoyOut}" />
    <!-- Buoy Touch ACK -> Feedback Loop into Timer Gate -->
    <path d="M 1026 172 L 1026 190 L 858 190 L 858 344 L 846 344" class="${wAckBack}" />

    <!-- Timer Gate -> qnx6 Outbox -> OpenClaw / Bernie -->
    <path d="M 846 362 L 872 362 L 872 284 L 894 284" class="${wOutbox}" />
    <path d="M 1026 336 L 1026 368" class="${wAgent}" />

    <!-- COL 1: SENSOR NODES -->
    <g transform="translate(22, 60)">
      <rect width="200" height="94" rx="6" class="${bDht}" />
      <text x="12" y="20" class="f-tag">ESP8266 // DHT22</text>
      <text x="12" y="52" class="f-val ${!dhtFresh ? "f-val-warn" : isHot ? "f-val-crit" : ""}">${escapeHtml(dhtTemp)}</text>
      <text x="116" y="50" class="f-sub">${escapeHtml(dhtHum)}</text>
      <text x="12" y="79" class="f-tag">${escapeHtml((dht?.freshness || "WAIT").toUpperCase())} · ${escapeHtml(dht?.ageLabel || "no sample")}</text>
    </g>

    <g transform="translate(22, 180)">
      <rect width="200" height="94" rx="6" class="${bBuoyIn}" />
      <text x="12" y="20" class="f-tag">OFFICE BUOY // AHT20</text>
      <text x="12" y="52" class="f-val ${!buoyFresh ? "f-val-warn" : isHot ? "f-val-crit" : ""}">${escapeHtml(buoyTemp)}</text>
      <text x="116" y="50" class="f-sub">${escapeHtml(buoyHum)}</text>
      <text x="12" y="79" class="f-tag">${escapeHtml((buoy?.freshness || "READY").toUpperCase())} · ${escapeHtml(buoy?.ageLabel || "no sample")}</text>
    </g>

    <g transform="translate(22, 316)">
      <rect width="200" height="102" rx="6" class="${bOut}" />
      <text x="12" y="20" class="f-tag">OUTDOOR // DOWNTOWN HALIFAX</text>
      <text x="12" y="52" class="f-val ${!outFresh || isWeather ? "f-val-warn" : ""}">${escapeHtml(outTemp)}</text>
      <text x="112" y="50" class="f-sub">[${escapeHtml(outStatus)}]</text>
      <text x="12" y="74" class="f-tag">${escapeHtml(out?.ageLabel || "no sample")} · WAN CONTEXT</text>
      <text x="12" y="91" class="f-tag">NEVER COUNTS AS COOLING</text>
    </g>

    <!-- COL 2: IF / AND LOGIC GATES -->
    <g transform="translate(266, 94)">
      <rect width="232" height="82" rx="6" class="${bGate1}" />
      <text x="14" y="24" class="f-gate-title">IF INDOOR &gt;= THRESHOLD</text>
      <text x="14" y="46" class="f-gate-cond">SUSTAINED (CLOCK_MONOTONIC)</text>
      <text x="14" y="67" class="f-sub">${isHot ? "▶ TRUE (HEAT ACTIVE)" : vm.current ? "▷ NO ACTIVE HEAT" : "▷ INPUT UNKNOWN"}</text>
    </g>

    <g transform="translate(266, 212)">
      <rect width="232" height="82" rx="6" class="${bGateRoom}" />
      <text x="14" y="24" class="f-gate-title">AND OUTDOOR COOLER / STALE</text>
      <text x="14" y="46" class="f-gate-cond">ΔT &gt;= MARGIN OR UNKNOWN</text>
      <text x="14" y="67" class="f-sub">${isRoomFault ? "▶ ROOM_INCIDENT" : isUnknownOut ? "▶ UNKNOWN_OUTDOOR" : "▷ STANDBY"}</text>
    </g>

    <g transform="translate(266, 330)">
      <rect width="232" height="82" rx="6" class="${bGateWeather}" />
      <text x="14" y="24" class="f-gate-title">FRESH OUTDOOR READING</text>
      <text x="14" y="46" class="f-gate-cond">INDOOR − OUTDOOR &lt; MARGIN</text>
      <text x="14" y="67" class="f-sub">${isWeather ? "▶ WEATHER (NOT FAULT)" : "▷ STANDBY"}</text>
    </g>

    <!-- COL 3: CENTRAL QNX STATE + LOBSTER DEX + TIMER GATE -->
    <g transform="translate(546, 60)">
      <rect width="300" height="190" rx="8" class="${bStateBox}" />
      <g transform="translate(10, 22) scale(1.2)">
        ${innerDex}
      </g>
      <text x="164" y="34" class="f-tag">/dev/clawx STATE</text>
      <text x="164" y="58" class="f-gate-title">${escapeHtml(vm.connected ? vm.incident.stateLabel.replace("WARNING_1_ESCALATED", "ESCALATED") : "[UNKNOWN]")}</text>
      <text x="164" y="86" class="f-tag">CLASSIFICATION</text>
      <text x="164" y="106" class="f-gate-cond">${escapeHtml(cls.toUpperCase())}</text>
      <text x="164" y="134" class="f-tag">AUTHORITY</text>
      <text x="164" y="154" class="f-sub">QNX 8.0 · 0 LLM CALLS</text>
      <text x="164" y="174" class="f-tag">${inc ? `EV #${escapeHtml(inc.event_id)} · REV ${escapeHtml(inc.revision)}` : vm.current ? "WATCHING SENSORS" : "NO CURRENT DATA"}</text>
    </g>

    <g transform="translate(546, 294)">
      <rect width="300" height="124" rx="6" class="${bGateTimer}" />
      <text x="14" y="24" class="f-gate-title">AND NOT ACKED &lt; DEADLINE</text>
      <text x="14" y="46" class="f-gate-cond">CLOCK_MONOTONIC + SIGEV_PULSE</text>
      <text x="14" y="82" class="f-val ${isEscalated ? "f-val-crit" : isAcked ? "" : "f-val-warn"}">${escapeHtml(shortTimer)}</text>
      <text x="14" y="106" class="f-sub">${isAcked ? "✓ TOUCH ACK CANCELLED TIMER" : isEscalated ? "▶ ESCALATION STATE" : isHot ? "TAP BUOY TO ACKNOWLEDGE" : "QNX OWNS THE DEADLINE"}</text>
    </g>

    <!-- COL 4: LOCAL BUOY + qnx6 OUTBOX + OPENCLAW BERNIE -->
    <g transform="translate(894, 60)">
      <rect width="264" height="112" rx="6" class="${bActBuoy}" />
      <text x="12" y="20" class="f-tag">LOCAL LAN // OFFICE BUOY (ESP32)</text>
      <text x="12" y="48" class="f-gate-title">${isAcked ? "ACK RECORDED" : isHot ? "ALERT REQUESTED" : "NO DISPLAY EVIDENCE"}</text>
      <text x="12" y="72" class="f-sub">${isAcked ? "◀ SIGNED ACK SENT TO QNX" : "QNX UDP · WORKS WITHOUT WAN"}</text>
      <text x="12" y="95" class="f-tag">LAN PATH · NO AGENT REQUIRED</text>
    </g>

    <g transform="translate(894, 240)">
      <rect width="264" height="96" rx="6" class="${bOutbox}" />
      <text x="12" y="20" class="f-tag">DURABLE // qnx6 OUTBOX -&gt; /ingest</text>
      <text x="12" y="48" class="f-gate-title">${vm.incident.reconcile?.snapshot_seq ? "LAST SNAPSHOT " + escapeHtml(vm.incident.reconcile.snapshot_seq) : "NO SNAPSHOT"}</text>
      <text x="12" y="74" class="f-sub">OUTBOX WATERMARK: ${escapeHtml(vm.incident.reconcile?.outbox_watermark ?? 0)}</text>
    </g>

    <g transform="translate(894, 368)">
      <rect width="264" height="98" rx="6" class="${bOpenClaw}" />
      <text x="12" y="20" class="f-tag">OPENCLAW // ${escapeHtml(esc.agentModel.toUpperCase())}</text>
      <text x="12" y="48" class="f-gate-title">${escapeHtml(ocHeadline)}</text>
      <text x="12" y="72" class="f-sub">${escapeHtml(ocSub)}</text>
      <text x="12" y="89" class="f-tag">BOUNDED 15s DEX QUIP · SQLITE Q&amp;A</text>
    </g>
  </svg>`;
}

function renderIntoDom(vm) {
  const pillsEl = document.getElementById("status-pills");
  pillsEl.innerHTML = [vm.statuses.adapter, vm.statuses.qnx, vm.statuses.openclaw]
    .map((p) => `<span class="pill pill-${p.tone}">${escapeHtml(p.text)}</span>`)
    .join("");

  const ribbonEl = document.getElementById("summary-ribbon");
  if (ribbonEl) {
    ribbonEl.innerHTML = renderSummaryRibbon(vm);
  }

  const noticeEl = document.getElementById("disconnect-notice");
  if (!vm.connected) {
    noticeEl.hidden = false;
    noticeEl.textContent =
      "ADAPTER DISCONNECTED: Showing last known projection. QNX local control status is UNKNOWN (an unreachable adapter is NOT proof QNX stopped executing). Reconnecting automatically...";
  } else if (!vm.current) {
    noticeEl.hidden = false;
    noticeEl.textContent = "NO FRESH OFFICE READING · Last known data only. Check the Buoy and /dev/clawx directly.";
  } else {
    noticeEl.hidden = true;
  }

  const flowEl = document.getElementById("logic-flowchart");
  if (flowEl) {
    flowEl.innerHTML = renderFlowchartSvg(vm);
  }

  document.getElementById("dex-slot").innerHTML = vm.dexSvg;
  document.getElementById("incident-headline").innerHTML = [
    `<span class="pill pill-${vm.incident.tone}">STATE: ${escapeHtml(vm.incident.stateLabel)}</span>`,
    `<span class="pill pill-${vm.incident.classification.tone}">CLASS: ${escapeHtml(vm.incident.classification.text)}</span>`,
    `<span class="pill pill-muted">ACK: ${escapeHtml(vm.incident.ackLabel)}</span>`,
  ].join("");

  document.getElementById("incident-kpis").innerHTML = [
    `<div class="kv"><span class="kv-label">Projected Countdown</span><span class="kv-value">${escapeHtml(vm.incident.countdown)}</span></div>`,
    `<div class="kv"><span class="kv-label">Classification Basis</span><span class="kv-value">${escapeHtml(vm.incident.classification.detail)}</span></div>`,
    `<div class="kv"><span class="kv-label">Local Response</span><span class="kv-value">${escapeHtml(vm.incident.localResponse)}</span></div>`,
    `<div class="kv"><span class="kv-label">Upstream Response</span><span class="kv-value">${escapeHtml(vm.incident.upstreamResponse)}</span></div>`,
    `<div class="kv"><span class="kv-label">Escalation Agent / Lamp</span><span class="kv-value">${escapeHtml(vm.escalation.agentModel)} · ${escapeHtml(vm.escalation.haEntityId)}</span></div>`,
    `<div class="kv"><span class="kv-label">Reconcile Watermark</span><span class="kv-value">seq ${escapeHtml(vm.incident.reconcile?.snapshot_seq ?? 0)} / outbox ${escapeHtml(vm.incident.reconcile?.outbox_watermark ?? 0)}</span></div>`,
  ].join("");

  document.getElementById("incident-raw").textContent = JSON.stringify(
    { active_incident: vm.incident.raw, reconcile: vm.incident.reconcile, escalation: vm.escalation },
    null,
    2
  );

  const indoorEl = document.getElementById("indoor-list");
  indoorEl.innerHTML = vm.indoorSensors.length
    ? vm.indoorSensors
        .map(
          (s) => `
          <div class="sensor-row">
            <div class="row-head">
              <span>${escapeHtml(s.entity_id)} (${escapeHtml(s.readings?.temp_c ?? "--")} °C · ${escapeHtml(s.ageLabel)})</span>
              <span class="pill pill-${s.badge.tone}">${escapeHtml(s.badge.text)}</span>
            </div>
          </div>`
        )
        .join("")
    : `<div class="row-meta">No indoor sensor observations received yet.</div>`;

  const out = vm.outdoor;
  document.getElementById("outdoor-panel").innerHTML = `
    <div class="sensor-row">
      <div class="row-head">
        <span>${escapeHtml(out.entity_id)} (${escapeHtml(out.readings?.temp_c ?? "--")} °C · ${escapeHtml(out.ageLabel)})</span>
        <span class="pill pill-${out.badge.tone}">${escapeHtml(out.badge.text)}</span>
      </div>
    </div>`;

  const rackEl = document.getElementById("device-rack");
  rackEl.innerHTML = vm.devices.length
    ? vm.devices
        .map(
          (d) => `
          <div class="device-row">
            <div class="row-head">
              <span>${escapeHtml(d.entity_id)} [${escapeHtml(d.capability)}]</span>
              <span class="pill pill-${d.badge.tone}">${escapeHtml(d.badge.text)}</span>
            </div>
          </div>`
        )
        .join("")
    : `<div class="row-meta">No capability manifest ingested yet.</div>`;

  const tlEl = document.getElementById("timeline");
  tlEl.innerHTML = vm.timeline.length
    ? vm.timeline
        .map(
          (e) => `
          <li>
            <span class="ts">${escapeHtml(e.utc)} · [${escapeHtml(e.kind)}]</span>
            <span>${escapeHtml(e.summary)}</span>
          </li>`
        )
        .join("")
    : `<li class="ts">No events recorded yet.</li>`;
}

export function startConsoleApp({ pollMs = 2000 } = {}) {
  let lastData = { state: null, inventory: [], history: [], escalations: null };
  const params = new URLSearchParams(window.location.search);
  const rawNow = params.get("now_mono_ms");
  const refMonoMs = rawNow && /^\d+$/.test(rawNow) ? Number(rawNow) : null;

  let polling = false;
  async function refresh() {
    if (polling) return;
    polling = true;
    const suffix = refMonoMs !== null ? `?now_mono_ms=${refMonoMs}` : "";
    try {
      const [sRes, iRes, hRes, eRes] = await Promise.all([
        fetch(`/api/state${suffix}`, { signal: AbortSignal.timeout(2500) }),
        fetch(`/api/inventory${suffix}`, { signal: AbortSignal.timeout(2500) }),
        fetch(`/api/history?limit=40`, { signal: AbortSignal.timeout(2500) }),
        fetch(`/api/escalations`, { signal: AbortSignal.timeout(2500) }),
      ]);
      if (!sRes.ok || !iRes.ok || !hRes.ok) {
        throw new Error(`HTTP ${sRes.status}/${iRes.status}/${hRes.status}`);
      }
      const [state, inv, hist, esc] = await Promise.all([
        sRes.json(),
        iRes.json(),
        hRes.json(),
        eRes.ok ? eRes.json() : Promise.resolve(null),
      ]);
      lastData = { state, inventory: inv.devices || [], history: hist.events || [], escalations: esc };
      renderIntoDom(buildViewModel({ connected: true, ...lastData, refMonoMs }));
    } catch (err) {
      renderIntoDom(
        buildViewModel({ connected: false, ...lastData, refMonoMs, error: String(err.message || err) })
      );
    } finally {
      polling = false;
    }
  }

  refresh();
  return setInterval(refresh, pollMs);
}

if (typeof window !== "undefined" && typeof document !== "undefined") {
  startConsoleApp();
}
