import { dexMoodForState, renderDexSvg } from "./dex.mjs";

/* Pure projection helpers: console never computes alert rules or thresholds. */

export function formatClassification(cls) {
  switch (cls) {
    case "room_incident":
      return { text: "[ROOM INCIDENT]", tone: "crit", detail: "Indoor hot while outdoor is cooler" };
    case "weather":
      return { text: "[WEATHER — NOT ROOM FAULT]", tone: "warn", detail: "Indoor and outdoor both elevated" };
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

export function buildViewModel({ connected, state, inventory, history, refMonoMs = null, error = null }) {
  const inc = state?.active_incident || null;
  const mood = dexMoodForState(state, connected);
  const cls = formatClassification(inc ? inc.classification : state?.heat_classification);
  const outdoor = state?.outdoor_context || {
    entity_id: "outdoor.halifax.robieandnorth",
    locality: "wan",
    status: "missing",
    counts_as_cooling: false,
    readings: null,
  };
  const resp = state?.response_status || { local_receipt: null, upstream_escalation: null };

  return {
    connected,
    error,
    mood,
    dexSvg: renderDexSvg(mood),
    statuses: {
      adapter: connected
        ? { text: "ADAPTER: [CONNECTED]", tone: "ok" }
        : { text: "ADAPTER: [DISCONNECTED — RECONNECTING]", tone: "crit" },
      qnx: connected
        ? { text: "QNX LOCAL CONTROL: [AUTHORITATIVE]", tone: "ok" }
        : { text: "QNX LOCAL CONTROL: [UNKNOWN — ADAPTER UNREACHABLE]", tone: "warn" },
      openclaw: { text: "OPENCLAW CONSOLE: [PROJECTION ONLY]", tone: "muted" },
    },
    incident: {
      stateLabel: !connected
        ? "[UNKNOWN — ADAPTER DISCONNECTED]"
        : inc
          ? `[${String(inc.state).toUpperCase()}]`
          : "[NORMAL]",
      tone: !connected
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
    indoorSensors: (state?.indoor_sensors || []).map((s) => ({
      ...s,
      badge: formatFreshness(s.freshness, false),
    })),
    outdoor: {
      ...outdoor,
      badge: formatFreshness(outdoor.status, true),
    },
    devices: (inventory || []).map((d) => ({
      ...d,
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

function renderFlowchartSvg(vm) {
  const inc = vm.incident.raw;
  const st = inc?.state || "normal";
  const cls = inc?.classification || "none";
  const isAcked = Boolean(inc?.acked);
  const isEscalated = st === "warning_1_escalated" || st === "warning_2";
  const isHot = st === "warning_1" || isEscalated;
  const isRoomFault = isHot && cls === "room_incident";
  const isWeather = isHot && cls === "weather";
  const isUnknownOut = isHot && cls === "unknown";

  /* Sensor readings */
  const dht = vm.indoorSensors.find((s) => s.entity_id.includes("dht")) || vm.indoorSensors[0] || null;
  const buoy = vm.indoorSensors.find((s) => s.entity_id.includes("buoy")) || vm.indoorSensors[1] || null;
  const out = vm.outdoor;

  const dhtTemp = dht?.readings?.temp_c !== undefined ? `${dht.readings.temp_c}°C` : "--°C";
  const dhtHum = dht?.readings?.humidity_pct !== undefined ? `${dht.readings.humidity_pct}% RH` : "NO DATA";
  const dhtFresh = dht?.freshness === "fresh";

  const buoyTemp = buoy?.readings?.temp_c !== undefined ? `${buoy.readings.temp_c}°C` : "--°C";
  const buoyHum = buoy?.readings?.humidity_pct !== undefined ? `${buoy.readings.humidity_pct}% RH` : "TOUCH NODE";
  const buoyFresh = buoy?.freshness === "fresh";

  const outTemp = out?.readings?.temp_c !== undefined ? `${out.readings.temp_c}°C` : "--°C";
  const outStatus = String(out?.status || "missing").toUpperCase();
  const outFresh = out?.status === "fresh";

  /* Short countdown for timer gate */
  const shortTimer = !vm.connected
    ? "QNX UNKNOWN"
    : !inc
      ? "15.0s IDLE"
      : isAcked
        ? "ACK CANCELLED"
        : String(vm.incident.countdown).split(" (")[0];

  /* Wire classes */
  const wIndoor = isHot ? "wire wire-on-crit" : dhtFresh || buoyFresh ? "wire wire-on-ok" : "wire";
  const wOutdoor = outFresh ? (isWeather ? "wire wire-dashed wire-on-warn" : "wire wire-dashed wire-on-ok") : "wire wire-dashed";
  const wRoomGate = isRoomFault || isUnknownOut ? "wire wire-on-crit" : "wire";
  const wWeatherGate = isWeather ? "wire wire-on-warn" : "wire";
  const wBuoyOut = isHot ? (isAcked ? "wire wire-on-ok" : "wire wire-on-crit") : "wire wire-on-ok";
  const wAckBack = isAcked ? "wire wire-on-ok" : "wire wire-dashed";
  const wEscOut = isEscalated ? "wire wire-on-crit" : "wire";

  /* Box classes */
  const bDht = isHot ? "f-box f-box-crit" : dhtFresh ? "f-box f-box-ok" : "f-box";
  const bBuoyIn = isHot ? "f-box f-box-crit" : buoyFresh ? "f-box f-box-ok" : "f-box";
  const bOut = !outFresh ? "f-box f-box-warn" : isWeather ? "f-box f-box-warn" : "f-box f-box-ok";

  const bGate1 = isHot ? "f-box f-box-crit" : "f-box f-box-ok";
  const bGateRoom = isRoomFault || isUnknownOut ? "f-box f-box-crit" : "f-box";
  const bGateWeather = isWeather ? "f-box f-box-warn" : "f-box";
  const bGateTimer = isEscalated ? "f-box f-box-crit" : isAcked ? "f-box f-box-ok" : isHot ? "f-box f-box-warn" : "f-box";

  const bStateBox = isEscalated ? "f-box f-box-crit" : isHot ? (isAcked ? "f-box f-box-ok" : "f-box f-box-warn") : "f-box f-box-ok";
  const bActBuoy = isHot ? (isAcked ? "f-box f-box-ok" : "f-box f-box-crit") : "f-box f-box-ok";
  const bActLamp = isHot ? "f-box f-box-crit" : "f-box";
  const bActWan = !vm.connected ? "f-box f-box-warn" : isEscalated ? "f-box f-box-crit" : "f-box f-box-ok";

  /* Inner Dex SVG (strip outer <svg> tag so we can place it at x=578, y=42) */
  const innerDex = vm.dexSvg
    .replace(/^<svg[^>]*>/, "")
    .replace(/<\/svg>$/, "");

  return `
  <svg class="flow-svg" viewBox="0 0 1160 470" role="img" aria-label="QNX 8.0 IF/AND Rule Flowchart">
    <!-- COLUMN HEADERS -->
    <text x="20" y="22" class="f-col-hdr">1. SENSORS (PRIO 10)</text>
    <text x="275" y="22" class="f-col-hdr">2. QNX IF / AND GATES (PRIO 14r)</text>
    <text x="565" y="22" class="f-col-hdr">3. ACTIVE QNX STATE &amp; TIMER</text>
    <text x="900" y="22" class="f-col-hdr">4. OUTPUTS (PRIO 9r)</text>

    <!-- =========================================================
         WIRES (DRAWN UNDER NODES)
         ========================================================= -->
    <!-- Sensors -> Gate 1 (IF INDOOR >= 26.5C) -->
    <path d="M 210 85 L 245 85 L 245 110 L 275 110" class="${wIndoor}" />
    <path d="M 210 205 L 245 205 L 245 130 L 275 130" class="${wIndoor}" />

    <!-- Outdoor Sensor -> AND Gates -->
    <path d="M 210 345 L 245 345 L 245 245 L 275 245" class="${wOutdoor}" />
    <path d="M 210 345 L 245 345 L 245 355 L 275 355" class="${wOutdoor}" />

    <!-- Gate 1 -> AND Gate A (Room Incident) & AND Gate B (Weather) -->
    <path d="M 385 155 L 385 195" class="${wIndoor}" />
    <path d="M 385 275 L 385 315" class="${wWeatherGate}" />

    <!-- AND Gate A / B -> Central QNX State Box -->
    <path d="M 505 235 L 535 235 L 535 135 L 565 135" class="${wRoomGate}" />
    <path d="M 505 355 L 545 355 L 545 165 L 565 165" class="${wWeatherGate}" />

    <!-- Central State Box -> Timer Gate -->
    <path d="M 700 225 L 700 275" class="${isHot ? "wire wire-on-warn" : "wire"}" />

    <!-- Central State Box -> Local Buoy & Penny's Lamp -->
    <path d="M 835 115 L 868 115 L 868 85 L 900 85" class="${wBuoyOut}" />
    <path d="M 835 145 L 868 145 L 868 215 L 900 215" class="${wBuoyOut}" />

    <!-- Buoy Touch ACK -> Feedback Loop into Timer Gate -->
    <path d="M 1020 135 L 1020 155 L 852 155 L 852 325 L 835 325" class="${wAckBack}" />

    <!-- Timer Gate -> qnx6 Outbox / OpenClaw / Discord -->
    <path d="M 835 350 L 900 350" class="${wEscOut}" />

    <!-- =========================================================
         COL 1: SENSOR NODES
         ========================================================= -->
    <!-- Node 1: ESP8266 DHT22 -->
    <g transform="translate(20, 40)">
      <rect width="190" height="92" rx="6" class="${bDht}" />
      <text x="12" y="20" class="f-tag">ESP8266 // DHT22</text>
      <text x="12" y="52" class="f-val ${isHot ? "f-val-crit" : ""}">${escapeHtml(dhtTemp)}</text>
      <text x="112" y="50" class="f-sub">${escapeHtml(dhtHum)}</text>
      <text x="12" y="78" class="f-tag">UDP :41234 · ${escapeHtml(dht?.freshness?.toUpperCase() || "WAIT")}</text>
    </g>

    <!-- Node 2: Office Buoy AHT20 -->
    <g transform="translate(20, 160)">
      <rect width="190" height="92" rx="6" class="${bBuoyIn}" />
      <text x="12" y="20" class="f-tag">OFFICE BUOY // AHT20</text>
      <text x="12" y="52" class="f-val ${isHot ? "f-val-crit" : ""}">${escapeHtml(buoyTemp)}</text>
      <text x="112" y="50" class="f-sub">${escapeHtml(buoyHum)}</text>
      <text x="12" y="78" class="f-tag">LOCAL LAN · ${escapeHtml(buoy?.freshness?.toUpperCase() || "READY")}</text>
    </g>

    <!-- Node 3: Outdoor Weather -->
    <g transform="translate(20, 295)">
      <rect width="190" height="98" rx="6" class="${bOut}" />
      <text x="12" y="20" class="f-tag">OUTDOOR // ROBIE&amp;NORTH</text>
      <text x="12" y="52" class="f-val ${!outFresh || isWeather ? "f-val-warn" : ""}">${escapeHtml(outTemp)}</text>
      <text x="112" y="50" class="f-sub">[${escapeHtml(outStatus)}]</text>
      <text x="12" y="78" class="f-tag">NEVER COUNTS AS COOLING</text>
    </g>

    <!-- =========================================================
         COL 2: IF / AND LOGIC GATES
         ========================================================= -->
    <!-- Gate 1: IF INDOOR >= 26.5 C -->
    <g transform="translate(275, 75)">
      <rect width="230" height="80" rx="6" class="${bGate1}" />
      <text x="14" y="24" class="f-gate-title">IF INDOOR &gt;= 26.5°C</text>
      <text x="14" y="46" class="f-gate-cond">SUSTAINED (CLOCK_MONOTONIC)</text>
      <text x="14" y="66" class="f-sub">${isHot ? "▶ TRUE (HEAT TRIGGERED)" : "▷ FALSE (NOMINAL)"}</text>
    </g>

    <!-- Gate 2A: AND OUTDOOR COOLER -> ROOM INCIDENT -->
    <g transform="translate(275, 195)">
      <rect width="230" height="80" rx="6" class="${bGateRoom}" />
      <text x="14" y="24" class="f-gate-title">AND ΔT &gt;= 3.0°C (OR STALE)</text>
      <text x="14" y="46" class="f-gate-cond">INDOOR HOT + OUTDOOR COOLER</text>
      <text x="14" y="66" class="f-sub">${isRoomFault ? "▶ ROOM_INCIDENT" : isUnknownOut ? "▶ UNKNOWN_OUTDOOR" : "▷ STANDBY"}</text>
    </g>

    <!-- Gate 2B: AND OUTDOOR HOT -> WEATHER -->
    <g transform="translate(275, 315)">
      <rect width="230" height="80" rx="6" class="${bGateWeather}" />
      <text x="14" y="24" class="f-gate-title">AND OUTDOOR HOT (&lt;3°C)</text>
      <text x="14" y="46" class="f-gate-cond">BOTH ELEVATED (SUMMER DAY)</text>
      <text x="14" y="66" class="f-sub">${isWeather ? "▶ WEATHER (NOT ROOM FAULT)" : "▷ STANDBY"}</text>
    </g>

    <!-- =========================================================
         COL 3: CENTRAL QNX STATE + ANGRY CLAW DEX + TIMER GATE
         ========================================================= -->
    <!-- Central State + Angry Claw Dex -->
    <g transform="translate(565, 40)">
      <rect width="270" height="185" rx="8" class="${bStateBox}" />
      <!-- Embedded Lobster Dex SVG -->
      <g transform="translate(10, 18) scale(1.18)">
        ${innerDex}
      </g>
      <text x="156" y="34" class="f-tag">/dev/clawx STATE</text>
      <text x="156" y="60" class="f-gate-title">${escapeHtml(vm.incident.stateLabel)}</text>
      <text x="156" y="88" class="f-tag">CLASSIFICATION</text>
      <text x="156" y="108" class="f-gate-cond">${escapeHtml(cls.toUpperCase())}</text>
      <text x="156" y="136" class="f-tag">QNX KERNEL EVAL</text>
      <text x="156" y="156" class="f-sub">35 µs · 0 LLM TOKENS</text>
    </g>

    <!-- Gate 3: AND NOT ACKED WITHIN 15s DEADLINE -->
    <g transform="translate(565, 275)">
      <rect width="270" height="120" rx="6" class="${bGateTimer}" />
      <text x="14" y="24" class="f-gate-title">AND NOT ACKED &lt; DEADLINE</text>
      <text x="14" y="46" class="f-gate-cond">SIGEV_PULSE_PRIO_INHERIT</text>
      <text x="14" y="80" class="f-val ${isEscalated ? "f-val-crit" : isAcked ? "" : "f-val-warn"}">${escapeHtml(shortTimer)}</text>
      <text x="14" y="104" class="f-sub">${isAcked ? "✓ TOUCH ACK CANCELLED TIMER" : isEscalated ? "▶ DEADLINE EXPIRED -> ESCALATE" : "WAITING FOR BUOY TOUCH ACK"}</text>
    </g>

    <!-- =========================================================
         COL 4: OUTPUT ACTUATOR & ESCALATION NODES
         ========================================================= -->
    <!-- Output 1: Office Claw Buoy Alert + Touch ACK -->
    <g transform="translate(900, 40)">
      <rect width="240" height="95" rx="6" class="${bActBuoy}" />
      <text x="12" y="20" class="f-tag">LOCAL // CLAW BUOY (ESP32)</text>
      <text x="12" y="48" class="f-gate-title">${isAcked ? "ACKED BY TOUCH ✓" : isHot ? "ALERTING ON SCREEN !" : "IDLE // READY"}</text>
      <text x="12" y="72" class="f-sub">${isAcked ? "◀ SENT ACK PULSE TO QNX" : "TAP SCREEN TO ACKNOWLEDGE"}</text>
    </g>

    <!-- Output 2: Penny's Lamp Local Actuator -->
    <g transform="translate(900, 170)">
      <rect width="240" height="95" rx="6" class="${bActLamp}" />
      <text x="12" y="20" class="f-tag">LOCAL // PENNY'S LAMP</text>
      <text x="12" y="48" class="f-gate-title">${isHot ? (isWeather ? "AMBER (WEATHER)" : "RED-ORANGE (FAULT)") : "OFF // NOMINAL"}</text>
      <text x="12" y="72" class="f-sub">WORKS WITH OPENCLAW STOPPED</text>
    </g>

    <!-- Output 3: qnx6 Outbox -> OpenClaw & Discord -->
    <g transform="translate(900, 300)">
      <rect width="240" height="95" rx="6" class="${bActWan}" />
      <text x="12" y="20" class="f-tag">WAN // qnx6 OUTBOX -&gt; OPENCLAW</text>
      <text x="12" y="48" class="f-gate-title">${!vm.connected ? "ISOLATED (QUEUING ON qnx6)" : isEscalated ? "DISCORD + HA ESCALATED" : "SYNCED (SEQ " + escapeHtml(vm.incident.reconcile?.outbox_watermark ?? 0) + ")"}</text>
      <text x="12" y="72" class="f-sub">${!vm.connected ? "QNX LOCAL LOOP UNAFFECTED" : "BOUNDED 15s DEX QUIP"}</text>
    </g>
  </svg>`;
}

function renderIntoDom(vm) {
  const pillsEl = document.getElementById("status-pills");
  pillsEl.innerHTML = [vm.statuses.adapter, vm.statuses.qnx, vm.statuses.openclaw]
    .map((p) => `<span class="pill pill-${p.tone}">${escapeHtml(p.text)}</span>`)
    .join("");

  const noticeEl = document.getElementById("disconnect-notice");
  if (!vm.connected) {
    noticeEl.hidden = false;
    noticeEl.textContent =
      "ADAPTER DISCONNECTED: Showing last known projection. QNX local control status is UNKNOWN (an unreachable adapter is NOT proof QNX stopped executing). Reconnecting automatically...";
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
    `<div class="kv"><span class="kv-label">Authoritative Countdown</span><span class="kv-value">${escapeHtml(vm.incident.countdown)}</span></div>`,
    `<div class="kv"><span class="kv-label">Classification Basis</span><span class="kv-value">${escapeHtml(vm.incident.classification.detail)}</span></div>`,
    `<div class="kv"><span class="kv-label">Local Response</span><span class="kv-value">${escapeHtml(vm.incident.localResponse)}</span></div>`,
    `<div class="kv"><span class="kv-label">Upstream Response</span><span class="kv-value">${escapeHtml(vm.incident.upstreamResponse)}</span></div>`,
    `<div class="kv"><span class="kv-label">Reconcile Watermark</span><span class="kv-value">seq ${escapeHtml(vm.incident.reconcile?.snapshot_seq ?? 0)} / outbox ${escapeHtml(vm.incident.reconcile?.outbox_watermark ?? 0)}</span></div>`,
  ].join("");

  document.getElementById("incident-raw").textContent = JSON.stringify(
    { active_incident: vm.incident.raw, reconcile: vm.incident.reconcile },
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
              <span>${escapeHtml(s.entity_id)} (${escapeHtml(s.readings?.temp_c ?? "--")} °C)</span>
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
        <span>${escapeHtml(out.entity_id)} (${escapeHtml(out.readings?.temp_c ?? "--")} °C)</span>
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
  let lastData = { state: null, inventory: [], history: [] };
  const params = new URLSearchParams(window.location.search);
  const rawNow = params.get("now_mono_ms");
  const refMonoMs = rawNow && /^\d+$/.test(rawNow) ? Number(rawNow) : null;

  async function refresh() {
    const suffix = refMonoMs !== null ? `?now_mono_ms=${refMonoMs}` : "";
    try {
      const [sRes, iRes, hRes] = await Promise.all([
        fetch(`/api/state${suffix}`, { signal: AbortSignal.timeout(2500) }),
        fetch(`/api/inventory${suffix}`, { signal: AbortSignal.timeout(2500) }),
        fetch(`/api/history?limit=40`, { signal: AbortSignal.timeout(2500) }),
      ]);
      if (!sRes.ok || !iRes.ok || !hRes.ok) {
        throw new Error(`HTTP ${sRes.status}/${iRes.status}/${hRes.status}`);
      }
      const [state, inv, hist] = await Promise.all([sRes.json(), iRes.json(), hRes.json()]);
      lastData = { state, inventory: inv.devices || [], history: hist.events || [] };
      renderIntoDom(buildViewModel({ connected: true, ...lastData, refMonoMs }));
    } catch (err) {
      renderIntoDom(
        buildViewModel({ connected: false, ...lastData, refMonoMs, error: String(err.message || err) })
      );
    }
  }

  refresh();
  return setInterval(refresh, pollMs);
}

if (typeof window !== "undefined" && typeof document !== "undefined") {
  startConsoleApp();
}
