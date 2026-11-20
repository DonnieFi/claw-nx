import crypto from "node:crypto";
import fs from "node:fs";

export const SCHEMA_VERSION = "1.0.0";
export const MAX_MESSAGE_BYTES = 2048;

function sortCanonical(value) {
  if (Array.isArray(value)) {
    return value.map(sortCanonical);
  }
  if (value !== null && typeof value === "object") {
    const out = {};
    for (const key of Object.keys(value).sort()) {
      out[key] = sortCanonical(value[key]);
    }
    return out;
  }
  return value;
}

export function canonicalSigningBytes(message) {
  const clone = structuredClone(message);
  if (clone.auth && typeof clone.auth === "object") {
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
  const entry = keyring[out.auth.key_id];
  if (!entry) {
    throw new Error(`unknown key_id: ${out.auth.key_id}`);
  }
  out.auth.mac = computeMac(out, entry.secret);
  return out;
}

export function loadKeyring(keyringPath) {
  return JSON.parse(fs.readFileSync(keyringPath, "utf8"));
}

export function verifyMessage(message, keyring) {
  if (!message || typeof message !== "object" || Array.isArray(message)) {
    return { ok: false, reason: "invalid_type" };
  }
  const size = Buffer.byteLength(JSON.stringify(message), "utf8");
  if (size > MAX_MESSAGE_BYTES) {
    return { ok: false, reason: `payload_too_large:${size}>${MAX_MESSAGE_BYTES}` };
  }
  if (message.schema_version !== SCHEMA_VERSION) {
    return { ok: false, reason: "invalid_schema_version" };
  }
  if (!keyring) {
    return { ok: true };
  }
  const auth = message.auth;
  if (!auth || auth.scheme !== "hmac-sha256" || !auth.key_id || !auth.mac) {
    return { ok: false, reason: "unauthorized_peer:malformed_auth" };
  }
  const entry = keyring[auth.key_id];
  if (!entry) {
    return { ok: false, reason: "unauthorized_peer:unknown_key_id" };
  }
  if (entry.peer_id !== message.peer_id) {
    return { ok: false, reason: "unauthorized_peer:peer_key_mismatch" };
  }
  if (!Array.isArray(entry.allowed_kinds) || !entry.allowed_kinds.includes(message.kind)) {
    return { ok: false, reason: "unauthorized_peer:kind_not_permitted" };
  }
  const expected = computeMac(message, entry.secret);
  const gotBuf = Buffer.from(String(auth.mac), "utf8");
  const expBuf = Buffer.from(expected, "utf8");
  if (gotBuf.length !== expBuf.length || !crypto.timingSafeEqual(gotBuf, expBuf)) {
    return { ok: false, reason: "unauthorized_peer:bad_mac" };
  }
  return { ok: true };
}
