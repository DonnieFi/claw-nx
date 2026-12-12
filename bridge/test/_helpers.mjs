import { randomBytes } from "node:crypto";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { loadKeyring, signMessage } from "../src/auth.mjs";

const HERE = path.dirname(fileURLToPath(import.meta.url));
export const BRIDGE = path.resolve(HERE, "..");
export const REPO = path.resolve(BRIDGE, "..");
export const VALID_DIR = path.join(REPO, "protocol/v1/fixtures/valid");
export const KEYRING = loadKeyring(path.join(REPO, "protocol/v1/fixtures/test_keyring.json"));

// Live-mode tests use process-local keys with no production permissions.
export const EPHEMERAL_KEYS = structuredClone(KEYRING);
for (const peer of Object.values(EPHEMERAL_KEYS)) peer.secret = randomBytes(32).toString("hex");

export function loadFixture(name) {
  return JSON.parse(fs.readFileSync(path.join(VALID_DIR, name), "utf8"));
}

export function makeEscalationCmd({
  eventId = 1,
  revision = 2,
  level = "warning_1_escalated",
  classification = "room_incident",
  issued = 40000,
  expires = 60000,
} = {}) {
  const base = loadFixture("cmd_buoy_warning1.json");
  base.command_id = `cmd-ev${eventId}-rev${revision}-esc`;
  base.event_id = eventId;
  base.revision = revision;
  base.action = "escalate_upstream";
  base.idempotency_key = `ev${eventId}-rev${revision}-escalate`;
  base.issued_mono_ms = issued;
  base.sent_mono_ms = issued;
  base.expires_mono_ms = expires;
  base.params = { level, classification, mascot: "dex_hot_default" };
  return signMessage(base, KEYRING);
}

export async function listenLocal(server) {
  await new Promise((r) => server.listen(0, "127.0.0.1", r));
  const { port } = server.address();
  return {
    port,
    base: `http://127.0.0.1:${port}`,
    close: () => new Promise((r) => server.close(r)),
  };
}

export function postJson(url, body) {
  return fetch(url, {
    method: "POST",
    headers: { "content-type": "application/json" },
    body: JSON.stringify(body),
  });
}
