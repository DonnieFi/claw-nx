/* Original geometric SVG portraits for Lobster Dex (Fallout/SCADA Annunciator Edition, zero external assets). */

const PALETTES = {
  calm: { shell: "#d94f3d", accent: "#4af626", eye: "#0b110d", glow: "#122618", tag: "CALM // NOMINAL" },
  unknown: { shell: "#e07a2e", accent: "#fbbf24", eye: "#0b110d", glow: "#291d0c", tag: "HEAT // UNKNOWN" },
  room_incident: { shell: "#ff443a", accent: "#ffb000", eye: "#0b110d", glow: "#2d110f", tag: "HOT ROOM FAULT" },
  weather: { shell: "#e07a2e", accent: "#fbbf24", eye: "#0b110d", glow: "#291d0c", tag: "WEATHER ADV" },
  acked: { shell: "#cc5643", accent: "#4af626", eye: "#0b110d", glow: "#102416", tag: "ACKED // HOLD" },
  unavailable: { shell: "#7d8580", accent: "#cbd5e1", eye: "#0b110d", glow: "#161a18", tag: "NO SIGNAL" },
  disconnected: { shell: "#64748b", accent: "#f59e0b", eye: "#0b110d", glow: "#1e1910", tag: "LINK OFFLINE" },
};

// Only the office ESP feeds the rule. The Buoy is independent telemetry.
export function officeSensor(sensors = []) {
  return sensors.find(s => s.device_id === "esp8266.office.1" || s.entity_id === "room.office.dht11");
}

export function dexMoodForState(state, connected = true) {
  if (!connected) {
    return "disconnected";
  }
  const inc = state?.active_incident;
  /* Never mask an active alert behind NO SIGNAL if a sensor drops out mid-incident. */
  if (inc && inc.state !== "normal") {
    if (inc.acked && inc.state !== "warning_2") {
      return "acked";
    }
    if (inc.classification === "weather") {
      return "weather";
    }
    return inc.classification === "room_incident" ? "room_incident" : "unknown";
  }
  const indoor = state?.indoor_sensors || [];
  if (officeSensor(indoor)?.freshness !== "fresh") {
    return "unavailable";
  }
  return "calm";
}

export function renderDexSvg(mood = "calm") {
  const p = PALETTES[mood] || PALETTES.calm;
  const isAngry = mood === "room_incident";

  /* Furious V-brows and raised snapping pincers when in room_incident */
  const brow = isAngry
    ? '<path d="M35 39 L51 48 M85 39 L69 48" stroke="#0b110d" stroke-width="4" stroke-linecap="round"/>'
    : mood === "weather"
      ? '<path d="M38 42 L50 45 M82 42 L70 45" stroke="#0b110d" stroke-width="3" stroke-linecap="round"/>'
      : mood === "acked"
        ? '<path d="M40 44 L48 44 M72 44 L80 44" stroke="#0b110d" stroke-width="3" stroke-linecap="round"/>'
        : "";

  const mouth = isAngry
    ? '<path d="M45 68 Q60 55 75 68 Z" fill="#0b110d" stroke="#ffb000" stroke-width="1.5"/>'
    : mood === "unavailable" || mood === "disconnected"
      ? '<line x1="48" y1="64" x2="72" y2="64" stroke="#0b110d" stroke-width="3" stroke-linecap="round"/>'
      : '<path d="M48 61 Q60 69 72 61" fill="none" stroke="#0b110d" stroke-width="3" stroke-linecap="round"/>';

  const leftClaw = isAngry
    ? '<path d="M22 38 C8 26 6 52 20 58 L33 54 L25 45 L18 44 L26 40 Z" fill="' + p.shell + '" stroke="#ffb000" stroke-width="2"/>'
    : '<path d="M24 52 C14 48 14 66 26 68 L34 62 Z" fill="' + p.shell + '" stroke="#101413" stroke-width="2"/>';

  const rightClaw = isAngry
    ? '<path d="M98 38 C112 26 114 52 100 58 L87 54 L95 45 L102 44 L94 40 Z" fill="' + p.shell + '" stroke="#ffb000" stroke-width="2"/>'
    : '<path d="M96 52 C106 48 106 66 94 68 L86 62 Z" fill="' + p.shell + '" stroke="#101413" stroke-width="2"/>';

  const steam = isAngry
    ? '<path d="M30 22 Q26 14 32 10 M90 22 Q94 14 88 10" fill="none" stroke="#ffb000" stroke-width="2.5" stroke-linecap="round"/>'
    : "";

  const badge = isAngry
    ? '<path d="M94 18 L102 32 L86 32 Z" fill="' + p.accent + '" stroke="#101413" stroke-width="1.5"/><text x="94" y="30" text-anchor="middle" fill="#101413" font-family="monospace" font-size="10" font-weight="bold">!</text>'
    : mood === "weather"
      ? '<circle cx="92" cy="26" r="7" fill="' + p.accent + '" stroke="#101413" stroke-width="1.5"/>'
      : mood === "acked"
        ? '<path d="M86 28 L91 33 L100 22" fill="none" stroke="' + p.accent + '" stroke-width="3" stroke-linecap="round"/>'
        : "";

  return [
    `<svg viewBox="0 0 120 120" width="136" height="136" role="img" aria-label="Lobster Dex status ${p.tag}" xmlns="http://www.w3.org/2000/svg">`,
    `  <rect x="3" y="3" width="114" height="114" rx="8" fill="${p.glow}" stroke="${p.accent}" stroke-width="2.5"/>`,
    `  <line x1="3" y1="94" x2="117" y2="94" stroke="${p.accent}" stroke-width="1" stroke-dasharray="3,3"/>`,
    `  ${steam}`,
    `  <path d="M45 30 Q36 14 26 16 M75 30 Q84 14 94 16" fill="none" stroke="${p.shell}" stroke-width="3" stroke-linecap="round"/>`,
    `  ${leftClaw}`,
    `  ${rightClaw}`,
    `  <ellipse cx="60" cy="58" rx="28" ry="25" fill="${p.shell}" stroke="#101413" stroke-width="2"/>`,
    `  <rect x="44" y="81" width="32" height="9" rx="4" fill="${p.shell}" stroke="#101413" stroke-width="2"/>`,
    `  <circle cx="48" cy="50" r="4.5" fill="${p.eye}"/>`,
    `  <circle cx="72" cy="50" r="4.5" fill="${p.eye}"/>`,
    `  <circle cx="49" cy="49" r="1.3" fill="${p.accent}"/>`,
    `  <circle cx="73" cy="49" r="1.3" fill="${p.accent}"/>`,
    `  ${brow}`,
    `  ${mouth}`,
    `  ${badge}`,
    `  <text x="60" y="108" text-anchor="middle" fill="${p.accent}" font-family="monospace" font-size="9.5" font-weight="bold">${p.tag}</text>`,
    `</svg>`,
  ].join("\n");
}
