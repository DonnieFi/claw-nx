import { loadKeyring } from "./auth.mjs";
import { AdapterStore } from "./store.mjs";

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
      execute: (params = {}) => ({
        devices: store.getDeviceInventory(params.now_mono_ms ?? Date.now()),
      }),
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
      execute: (params = {}) => store.getRoomState(params.now_mono_ms ?? Date.now()),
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
      execute: (params = {}) => ({
        events: store.getEventHistory({
          eventId: params.event_id ?? null,
          kind: params.kind ?? null,
          limit: params.limit ?? 50,
        }),
      }),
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
      execute: (params = {}) => store.explainRoom(params.now_mono_ms ?? Date.now(), params.limit ?? 25),
    },
  ];
}

/* OpenClaw plugin entry point: binds plugin-owned SQLite store and registers grounded tools. */
export function register(api, options = {}) {
  const cfg = { ...(api?.config ?? {}), ...options };
  const keyring = cfg.keyring ?? (cfg.keyringPath ? loadKeyring(cfg.keyringPath) : null);
  const store = cfg.store ?? new AdapterStore({ dbPath: cfg.dbPath ?? ":memory:", keyring });
  const tools = createTools(store);

  if (api && typeof api.registerTool === "function") {
    for (const tool of tools) {
      api.registerTool(tool);
    }
  }
  return { store, tools };
}
