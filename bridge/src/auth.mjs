import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";

export const SCHEMA_VERSION = "1.0.0";
export const MAX_MESSAGE_BYTES = 2048;

const KINDS = new Set([
  "capability_manifest",
  "sensor_observation",
  "actuator_command",
  "command_receipt",
  "ack_event",
  "camera_metadata",
  "state_snapshot",
]);
const LOCALITIES = new Set(["local_lan", "wan"]);
const LOCATION_SCOPES = new Set(["indoor", "outdoor"]);
const QUALITIES = new Set(["ok", "degraded", "unavailable"]);
const RECEIPT_STAGES = new Set(["received", "applied", "rejected"]);
const OUTDOOR_STATUSES = new Set(["fresh", "stale", "missing"]);
const INCIDENT_STATES = new Set(["normal", "unavailable", "warning_1", "warning_1_escalated", "warning_2"]);
const INCIDENT_CLASSES = new Set(["none", "room_incident", "weather", "unknown"]);

export function expandHome(filePath) {
  if (typeof filePath !== "string") {
    return filePath;
  }
  if (filePath === "~") {
    return os.homedir();
  }
  if (filePath.startsWith("~/")) {
    return path.join(os.homedir(), filePath.slice(2));
  }
  return filePath;
}

function isPlainObject(v) {
  return v !== null && typeof v === "object" && !Array.isArray(v);
}

function isNonEmptyStr(v) {
  return typeof v === "string" && v.trim().length > 0;
}

function isNonNegInt(v) {
  return Number.isInteger(v) && v >= 0;
}

function isPosInt(v) {
  return Number.isInteger(v) && v >= 1;
}

function isIsoUtc(v) {
  return typeof v === "string" && v.length >= 20 && v.includes("T") && v.endsWith("Z");
}

function sortCanonical(value) {
  if (Array.isArray(value)) {
    return value.map(sortCanonical);
  }
  if (isPlainObject(value)) {
    const out = {};
    for (const key of Object.keys(value).sort()) {
      out[key] = sortCanonical(value[key]);
    }
    return out;
  }
  if (typeof value === "number" && !Number.isFinite(value)) {
    throw new Error("non_finite_number");
  }
  return value;
}

export function canonicalSigningBytes(message) {
  const clone = structuredClone(message);
  if (isPlainObject(clone.auth)) {
    delete clone.auth.mac;
  }
  return Buffer.from(JSON.stringify(sortCanonical(clone)), "utf8");
}

export function computeMac(message, secret) {
  return crypto
    .createHmac("sha256", Buffer.from(secret, "utf8"))
    .update(canonicalSigningBytes(message))
    .digest("hex");
}

export function signMessage(message, keyring) {
  const out = structuredClone(message);
  const keyId = out?.auth?.key_id;
  if (typeof keyId !== "string" || !Object.hasOwn(keyring, keyId)) {
    throw new Error(`unknown key_id: ${keyId}`);
  }
  out.auth.mac = computeMac(out, keyring[keyId].secret);
  return out;
}

export function loadKeyring(keyringPath) {
  return JSON.parse(fs.readFileSync(expandHome(keyringPath), "utf8"));
}

export function validateMessageShape(msg) {
  if (!isPlainObject(msg)) {
    return { ok: false, reason: "invalid_type" };
  }
  let size;
  try {
    size = Buffer.byteLength(JSON.stringify(sortCanonical(msg)), "utf8");
  } catch {
    return { ok: false, reason: "invalid_non_finite_number" };
  }
  if (size > MAX_MESSAGE_BYTES) {
    return { ok: false, reason: `payload_too_large:${size}>${MAX_MESSAGE_BYTES}` };
  }
  if (msg.schema_version !== SCHEMA_VERSION) {
    return { ok: false, reason: "invalid_schema_version" };
  }
  if (!KINDS.has(msg.kind)) {
    return { ok: false, reason: "invalid_kind" };
  }
  if (!isNonEmptyStr(msg.peer_id) || !isNonNegInt(msg.sent_mono_ms) || !isIsoUtc(msg.sent_utc)) {
    return { ok: false, reason: "invalid_envelope" };
  }

  switch (msg.kind) {
    case "capability_manifest":
      if (!Array.isArray(msg.devices) || msg.devices.length === 0) {
        return { ok: false, reason: "invalid_devices" };
      }
      for (const dev of msg.devices) {
        if (
          !isPlainObject(dev) ||
          !isNonEmptyStr(dev.entity_id) ||
          !isNonEmptyStr(dev.device_id) ||
          !isNonEmptyStr(dev.capability) ||
          !LOCALITIES.has(dev.locality) ||
          typeof dev.required_for_local_control !== "boolean" ||
          !isNonEmptyStr(dev.demo_scope) ||
          !isNonEmptyStr(dev.permission_basis) ||
          (dev.locality === "wan" && dev.required_for_local_control)
        ) {
          return { ok: false, reason: "invalid_device_entry" };
        }
      }
      return { ok: true };

    case "sensor_observation":
      if (msg.peer_id !== msg.device_id && !msg.peer_id.startsWith("adapter.")) {
        return { ok: false, reason: "unauthorized_peer:device_id_mismatch" };
      }
      if (
        !isNonEmptyStr(msg.device_id) ||
        !isNonEmptyStr(msg.entity_id) ||
        !LOCATION_SCOPES.has(msg.location_scope) ||
        !LOCALITIES.has(msg.locality) ||
        !isNonEmptyStr(msg.boot_id) ||
        !isPosInt(msg.seq) ||
        !isNonNegInt(msg.observed_mono_ms) ||
        !isIsoUtc(msg.observed_utc) ||
        !isPosInt(msg.freshness_ttl_ms) ||
        !QUALITIES.has(msg.quality) ||
        !isPlainObject(msg.readings) ||
        !isPlainObject(msg.units)
      ) {
        return { ok: false, reason: "invalid_sensor_observation" };
      }
      for (const val of Object.values(msg.readings)) {
        if (typeof val !== "number" || !Number.isFinite(val)) {
          return { ok: false, reason: "invalid_reading_value" };
        }
      }
      return { ok: true };

    case "actuator_command":
      if (
        !isNonEmptyStr(msg.command_id) ||
        !isNonNegInt(msg.event_id) ||
        !isPosInt(msg.revision) ||
        !isNonEmptyStr(msg.target_device_id) ||
        !isNonEmptyStr(msg.target_entity_id) ||
        !isNonEmptyStr(msg.action) ||
        !isPlainObject(msg.params) ||
        !isNonNegInt(msg.issued_mono_ms) ||
        !isNonNegInt(msg.expires_mono_ms) ||
        msg.expires_mono_ms <= msg.issued_mono_ms ||
        !isIsoUtc(msg.issued_utc) ||
        !isIsoUtc(msg.expires_utc) ||
        !isNonEmptyStr(msg.idempotency_key) ||
        !LOCALITIES.has(msg.locality)
      ) {
        return { ok: false, reason: "invalid_actuator_command" };
      }
      return { ok: true };

    case "command_receipt":
      if (msg.peer_id !== msg.device_id) {
        return { ok: false, reason: "unauthorized_peer:receipt_device_mismatch" };
      }
      if (
        !isNonEmptyStr(msg.receipt_id) ||
        !isNonEmptyStr(msg.command_id) ||
        !isNonNegInt(msg.event_id) ||
        !isPosInt(msg.revision) ||
        !RECEIPT_STAGES.has(msg.stage) ||
        !isNonNegInt(msg.applied_mono_ms) ||
        typeof msg.reason !== "string"
      ) {
        return { ok: false, reason: "invalid_command_receipt" };
      }
      return { ok: true };

    case "ack_event":
      if (msg.peer_id !== msg.device_id) {
        return { ok: false, reason: "unauthorized_peer:ack_device_mismatch" };
      }
      if (
        !isNonEmptyStr(msg.ack_id) ||
        !isPosInt(msg.event_id) ||
        !isPosInt(msg.revision) ||
        !isNonEmptyStr(msg.entity_id) ||
        !isNonEmptyStr(msg.boot_id) ||
        !isPosInt(msg.seq) ||
        !isNonNegInt(msg.acked_mono_ms) ||
        !isIsoUtc(msg.acked_utc)
      ) {
        return { ok: false, reason: "invalid_ack_event" };
      }
      return { ok: true };

    case "state_snapshot":
      if (
        !isNonEmptyStr(msg.snapshot_id) ||
        !isNonEmptyStr(msg.qnx_boot_id) ||
        !isPosInt(msg.snapshot_seq) ||
        !isNonNegInt(msg.captured_mono_ms) ||
        !isIsoUtc(msg.captured_utc) ||
        msg.suppress_obsolete_urgent !== true ||
        !Array.isArray(msg.devices) ||
        !msg.devices.every(isPlainObject) ||
        !isNonNegInt(msg.outbox_watermark) ||
        !isPlainObject(msg.outdoor_context) ||
        !OUTDOOR_STATUSES.has(msg.outdoor_context.status) ||
        !isPlainObject(msg.active_incident) ||
        !INCIDENT_STATES.has(msg.active_incident.state) ||
        !INCIDENT_CLASSES.has(msg.active_incident.classification) ||
        typeof msg.active_incident.acked !== "boolean"
      ) {
        return { ok: false, reason: "invalid_state_snapshot" };
      }
      return { ok: true };

    default:
      return { ok: true };
  }
}

export function verifyMessage(message, keyring) {
  const shape = validateMessageShape(message);
  if (!shape.ok) {
    return shape;
  }
  if (!keyring) {
    return { ok: true };
  }
  const auth = message.auth;
  if (!isPlainObject(auth) || auth.scheme !== "hmac-sha256" || !isNonEmptyStr(auth.key_id) || !isNonEmptyStr(auth.mac)) {
    return { ok: false, reason: "unauthorized_peer:malformed_auth" };
  }
  if (!Object.hasOwn(keyring, auth.key_id)) {
    return { ok: false, reason: "unauthorized_peer:unknown_key_id" };
  }
  const entry = keyring[auth.key_id];
  if (!isPlainObject(entry) || entry.peer_id !== message.peer_id) {
    return { ok: false, reason: "unauthorized_peer:peer_key_mismatch" };
  }
  if (!Array.isArray(entry.allowed_kinds) || !entry.allowed_kinds.includes(message.kind)) {
    return { ok: false, reason: "unauthorized_peer:kind_not_permitted" };
  }
  if (
    Array.isArray(entry.allowed_entities) &&
    (message.kind === "sensor_observation" || message.kind === "ack_event") &&
    !entry.allowed_entities.includes(message.entity_id)
  ) {
    return { ok: false, reason: "unauthorized_peer:entity_not_permitted" };
  }
  let expected;
  try {
    expected = computeMac(message, entry.secret);
  } catch {
    return { ok: false, reason: "invalid_non_finite_number" };
  }
  const gotBuf = Buffer.from(auth.mac, "utf8");
  const expBuf = Buffer.from(expected, "utf8");
  if (gotBuf.length !== expBuf.length || !crypto.timingSafeEqual(gotBuf, expBuf)) {
    return { ok: false, reason: "unauthorized_peer:bad_mac" };
  }
  return { ok: true };
}
