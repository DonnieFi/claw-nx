import { loadKeyring } from "./auth.mjs";
import { EscalationCoordinator, createEscalationFromEnv } from "./escalation.mjs";
import { createAdapterServer } from "./server.mjs";
import { AdapterStore } from "./store.mjs";

function safeParams(params) {
  return params && typeof params === "object" && !Array.isArray(params) ? params : {};
}

export function createTools(store) {
  return [
    {
      name: "clawx_device_inventory",
      description: "List QNX-managed home devices, local_lan vs wan locality, demo scope, and live observation freshness.",
      parameters: {
        type: "object",
        properties: {
          now_mono_ms: { type: "integer" },
        },
      },
      execute: (params) => {
        const p = safeParams(params);
        return {
          devices: store.getDeviceInventory(p.now_mono_ms ?? null),
        };
      },
    },
    {
      name: "clawx_room_state",
      description:
        "Return latest indoor readings, neighbor outdoor weather reading and freshness (fresh/stale/missing), and active room_incident vs weather vs unknown classification.",
      parameters: {
        type: "object",
        properties: {
          now_mono_ms: { type: "integer" },
        },
      },
      execute: (params) => {
        const p = safeParams(params);
        return store.getRoomState(p.now_mono_ms ?? null);
      },
    },
    {
      name: "clawx_event_history",
      description: "Query deduplicated chronological sensor, alert, acknowledgment, receipt, and snapshot events.",
      parameters: {
        type: "object",
        properties: {
          event_id: { type: "integer" },
          kind: { type: "string" },
          limit: { type: "integer" },
        },
      },
      execute: (params) => {
        const p = safeParams(params);
        return {
          events: store.getEventHistory({
            eventId: p.event_id ?? null,
            kind: p.kind ?? null,
            limit: p.limit ?? 50,
          }),
        };
      },
    },
    {
      name: "clawx_explain_room",
      description: "Return grounded state and chronological evidence answering what happened in the room.",
      parameters: {
        type: "object",
        properties: {
          now_mono_ms: { type: "integer" },
          limit: { type: "integer" },
        },
      },
      execute: (params) => {
        const p = safeParams(params);
        return store.explainRoom(p.now_mono_ms ?? null, p.limit ?? 25);
      },
    },
  ];
}

/* OpenClaw plugin entry point: binds plugin-owned SQLite store, registers grounded tools,
 * and optionally starts the HTTP ingest/console server when listenPort is configured. */
export function register(api, options = {}) {
  const cfg = { ...(api?.config ?? {}), ...options };
  const keyring = cfg.keyring ?? (cfg.keyringPath ? loadKeyring(cfg.keyringPath) : null);
  const store = cfg.store ?? new AdapterStore({ dbPath: cfg.dbPath ?? ":memory:", keyring });
  const escalation =
    cfg.escalation instanceof EscalationCoordinator
      ? cfg.escalation
      : cfg.escalation && typeof cfg.escalation === "object"
        ? new EscalationCoordinator({ store, ...cfg.escalation })
        : createEscalationFromEnv(store);
  const tools = createTools(store);

  if (api && typeof api.registerTool === "function") {
    for (const tool of tools) {
      api.registerTool(tool);
    }
  }

  let server = null;
  if (cfg.startServer !== false && Number.isInteger(cfg.listenPort) && cfg.listenPort >= 0) {
    const host = cfg.listenHost || "127.0.0.1";
    server = createAdapterServer({ store, escalation });
    server.listen(cfg.listenPort, host);
  }

  const stop = async () => {
    if (server) {
      await new Promise((r) => server.close(r));
      server = null;
    }
    store.close();
  };

  return { store, tools, escalation, server, stop };
}
