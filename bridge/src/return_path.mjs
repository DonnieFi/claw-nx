import dgram from "node:dgram";
import { SCHEMA_VERSION, signMessage } from "./auth.mjs";

const MAX_PERSONALITY_CHARS = 160;

function toIsoSecondsUtc(dateOrMs) {
  const d = dateOrMs instanceof Date ? dateOrMs : new Date(dateOrMs);
  return d.toISOString().replace(/\.\d{3}Z$/, "Z");
}

function sortKeysDeep(value) {
  if (Array.isArray(value)) {
    return value.map(sortKeysDeep);
  }
  if (value !== null && typeof value === "object") {
    const out = {};
    for (const k of Object.keys(value).sort()) {
      out[k] = sortKeysDeep(value[k]);
    }
    return out;
  }
  return value;
}

/**
 * Sanitize a Dex personality line to safe single-line printable ASCII (<= 160 chars),
 * stripping quotes/backslashes/control characters so QNX and ESP32 render it safely.
 */
export function sanitizePersonalityLine(text) {
  if (typeof text !== "string") {
    return "";
  }
  const cleaned = text
    .replace(/[\x00-\x1f\x7f"\\]+/g, " ")
    .replace(/[^\x20-\x7e]+/g, " ")
    .replace(/\s+/g, " ")
    .trim()
    .slice(0, MAX_PERSONALITY_CHARS);
  return cleaned;
}

/**
 * Build and sign the single narrow return-path command allowed from OpenClaw -> QNX:
 * `actuator_command` with `action: "display_personality"` only. General operator
 * commands are intentionally not supported here.
 */
export function buildDisplayPersonalityCommand({
  eventId,
  revision,
  text,
  ttlMs = 15000,
  nowMs = Date.now(),
  issuedMonoMs = null,
  expiresMonoMs = null,
  issuedUtc = null,
  expiresUtc = null,
  keyring,
  keyId = "test-openclaw-adapter",
  peerId = "adapter.openclaw",
  targetDeviceId = "qnx.orchestrator",
  targetEntityId = "buoy.office",
} = {}) {
  if (!Number.isInteger(eventId) || eventId < 1) {
    throw new Error("invalid_event_id");
  }
  if (!Number.isInteger(revision) || revision < 1) {
    throw new Error("invalid_revision");
  }
  const safeText = sanitizePersonalityLine(text);
  if (!safeText) {
    throw new Error("empty_personality_text");
  }
  if (!keyring || typeof keyring !== "object") {
    throw new Error("missing_keyring");
  }

  const effectiveIssuedMono = Number.isInteger(issuedMonoMs) && issuedMonoMs >= 0 ? issuedMonoMs : Math.trunc(nowMs);
  const effectiveExpiresMono =
    Number.isInteger(expiresMonoMs) && expiresMonoMs > effectiveIssuedMono
      ? expiresMonoMs
      : effectiveIssuedMono + Math.max(1000, Number(ttlMs) || 15000);
  const effectiveIssuedUtc = issuedUtc || toIsoSecondsUtc(nowMs);
  const effectiveExpiresUtc = expiresUtc || toIsoSecondsUtc(nowMs + Math.max(1000, Number(ttlMs) || 15000));

  const unsigned = {
    schema_version: SCHEMA_VERSION,
    kind: "actuator_command",
    peer_id: peerId,
    sent_mono_ms: effectiveIssuedMono,
    sent_utc: effectiveIssuedUtc,
    command_id: `cmd-dex-ev${eventId}-rev${revision}-${effectiveIssuedMono}`,
    idempotency_key: `dex-ev${eventId}-rev${revision}-${effectiveIssuedMono}`,
    event_id: eventId,
    revision,
    target_device_id: targetDeviceId,
    target_entity_id: targetEntityId,
    action: "display_personality",
    locality: "local_lan",
    issued_mono_ms: effectiveIssuedMono,
    issued_utc: effectiveIssuedUtc,
    expires_mono_ms: effectiveExpiresMono,
    expires_utc: effectiveExpiresUtc,
    params: {
      mascot: "dex_quip",
      text: safeText,
    },
    auth: {
      scheme: "hmac-sha256",
      key_id: keyId,
    },
  };

  const signed = sortKeysDeep(signMessage(unsigned, keyring));
  const wireJson = JSON.stringify(signed);
  if (Buffer.byteLength(wireJson, "utf8") > 2048) {
    throw new Error("personality_frame_too_large");
  }
  return { frame: signed, wireJson, text: safeText };
}

/**
 * Transmit one signed bounded `display_personality` UDP frame to QNX clawx_daemon.
 * QNX independently validates HMAC, event_id, revision, active alert state, and expiry.
 */
export function sendDisplayPersonalityUdp({ wireJson, host = "192.168.122.158", port = 41235 }) {
  const payload = Buffer.from(wireJson, "utf8");
  return new Promise((resolve, reject) => {
    const sock = dgram.createSocket("udp4");
    sock.send(payload, 0, payload.length, port, host, (err) => {
      sock.close();
      if (err) {
        reject(err);
      } else {
        resolve({ ok: true, bytes: payload.length, host, port });
      }
    });
  });
}
