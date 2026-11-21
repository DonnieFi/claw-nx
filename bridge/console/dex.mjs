/* Original geometric SVG portraits for Lobster Dex (zero external assets). */

const PALETTES = {
  calm: { shell: "#d94f3d", accent: "#6ee7b7", eye: "#101413", tag: "CALM" },
  room_incident: { shell: "#e85d3f", accent: "#ffb000", eye: "#101413", tag: "HOT ROOM" },
  weather: { shell: "#d97736", accent: "#fbbf24", eye: "#101413", tag: "WEATHER" },
  acked: { shell: "#cc5643", accent: "#4af626", eye: "#101413", tag: "ACKED" },
  unavailable: { shell: "#7d8580", accent: "#cbd5e1", eye: "#101413", tag: "NO SIGNAL" },
  disconnected: { shell: "#64748b", accent: "#f59e0b", eye: "#101413", tag: "OFFLINE" },
};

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
    return "room_incident";
  }
  const indoor = state?.indoor_sensors || [];
  if (indoor.length > 0 && indoor.every((s) => s.freshness !== "fresh")) {
    return "unavailable";
  }
  return "calm";
}

export function renderDexSvg(mood = "calm") {
  const p = PALETTES[mood] || PALETTES.calm;
  const brow =
    mood === "room_incident"
      ? '<path d="M38 42 L48 47 M82 42 L72 47" stroke="#101413" stroke-width="3" stroke-linecap="round"/>'
      : mood === "acked"
        ? '<path d="M40 44 L48 44 M72 44 L80 44" stroke="#101413" stroke-width="3" stroke-linecap="round"/>'
        : "";
  const mouth =
    mood === "room_incident"
      ? '<path d="M48 66 Q60 58 72 66" fill="none" stroke="#101413" stroke-width="3" stroke-linecap="round"/>'
      : mood === "unavailable" || mood === "disconnected"
        ? '<line x1="48" y1="64" x2="72" y2="64" stroke="#101413" stroke-width="3" stroke-linecap="round"/>'
        : '<path d="M48 61 Q60 69 72 61" fill="none" stroke="#101413" stroke-width="3" stroke-linecap="round"/>';
  const badge =
    mood === "room_incident"
      ? '<path d="M92 22 L98 34 L86 34 Z" fill="' + p.accent + '" stroke="#101413" stroke-width="1.5"/>'
      : mood === "weather"
        ? '<circle cx="92" cy="28" r="7" fill="' + p.accent + '" stroke="#101413" stroke-width="1.5"/>'
        : mood === "acked"
          ? '<path d="M86 28 L91 33 L100 22" fill="none" stroke="' + p.accent + '" stroke-width="3" stroke-linecap="round"/>'
          : "";

  return [
    `<svg viewBox="0 0 120 120" width="96" height="96" role="img" aria-label="Lobster Dex status ${p.tag}" xmlns="http://www.w3.org/2000/svg">`,
    `  <rect x="4" y="4" width="112" height="112" rx="10" fill="#151b19" stroke="${p.accent}" stroke-width="2"/>`,
    `  <path d="M45 30 Q36 14 26 16 M75 30 Q84 14 94 16" fill="none" stroke="${p.shell}" stroke-width="3" stroke-linecap="round"/>`,
    `  <path d="M24 52 C14 48 14 66 26 68 L34 62 Z" fill="${p.shell}" stroke="#101413" stroke-width="2"/>`,
    `  <path d="M96 52 C106 48 106 66 94 68 L86 62 Z" fill="${p.shell}" stroke="#101413" stroke-width="2"/>`,
    `  <ellipse cx="60" cy="60" rx="28" ry="26" fill="${p.shell}" stroke="#101413" stroke-width="2"/>`,
    `  <rect x="44" y="84" width="32" height="10" rx="4" fill="${p.shell}" stroke="#101413" stroke-width="2"/>`,
    `  <circle cx="48" cy="51" r="4" fill="${p.eye}"/>`,
    `  <circle cx="72" cy="51" r="4" fill="${p.eye}"/>`,
    `  ${brow}`,
    `  ${mouth}`,
    `  ${badge}`,
    `  <text x="60" y="109" text-anchor="middle" fill="${p.accent}" font-family="monospace" font-size="10" font-weight="bold">${p.tag}</text>`,
    `</svg>`,
  ].join("\n");
}
