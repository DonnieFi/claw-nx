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
            <div class="row-meta">
              device=${escapeHtml(s.device_id)} · locality=${escapeHtml(s.locality)} · humidity=${escapeHtml(s.readings?.humidity_pct ?? "--")}% · observed=${escapeHtml(s.observed_utc || "snapshot")}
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
      <div class="row-meta">
        locality=${escapeHtml(out.locality || "wan")} · counts_as_cooling=${escapeHtml(out.counts_as_cooling)} · observed=${escapeHtml(out.observed_utc || "none")}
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
            <div class="row-meta">
              ${escapeHtml(String(d.locality).toUpperCase())} · ${d.required_for_local_control ? "REQUIRED FOR LOCAL" : "OPTIONAL / NON-BLOCKING"} · scope=${escapeHtml(d.demo_scope)}
            </div>
            <details>
              <summary>Device details</summary>
              <pre>${escapeHtml(JSON.stringify(d, null, 2))}</pre>
            </details>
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
            <div class="ts">${escapeHtml(e.utc)} · mono=${escapeHtml(e.mono_ms)}ms · [${escapeHtml(e.kind)}]${e.event_id ? ` · ev#${escapeHtml(e.event_id)} r${escapeHtml(e.revision ?? "-")}` : ""}</div>
            <div>${escapeHtml(e.summary)}</div>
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
