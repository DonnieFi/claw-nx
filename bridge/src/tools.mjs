import fs from "node:fs";
import { createRequire } from "node:module";
import path from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import { expandHome, loadKeyring } from "./auth.mjs";
import { EscalationCoordinator, createEscalationFromEnv } from "./escalation.mjs";
import { createAdapterServer } from "./server.mjs";
import { AdapterStore } from "./store.mjs";

function safeParams(params) {
  return params && typeof params === "object" && !Array.isArray(params) ? params : {};
}

function asAgentToolResult(value) {
  return {
    content: [{ type: "text", text: JSON.stringify(value) }],
    details: value,
  };
}

export function createTools(storeOrGetter) {
  const getStore = typeof storeOrGetter === "function" ? storeOrGetter : () => storeOrGetter;
  const runWithStore = (fn) => {
    const store = getStore();
    if (!store) {
      return { ok: false, error: "claw_nx_adapter_store_not_ready" };
    }
    return fn(store);
  };

  return [
    {
      name: "clawx_device_inventory",
      label: "claw-nx Device Inventory",
      description:
        "List QNX-managed home devices (including the office ESP8266EX DHT22 and Office Buoy), local_lan vs wan locality, sequence numbers, wall-clock age, and live freshness.",
      parameters: {
        type: "object",
        additionalProperties: false,
        properties: {
          now_mono_ms: { type: "integer" },
        },
      },
      execute: (params) =>
        runWithStore((store) => {
          const p = safeParams(params);
          return {
            devices: store.getDeviceInventory(p.now_mono_ms ?? null),
          };
        }),
    },
    {
      name: "clawx_room_state",
      label: "claw-nx Room State",
      description:
        "Return latest QNX-ingested indoor sensor readings (office ESP8266EX DHT22 temp/humidity, device_id, boot_id, seq, exact age_ms/age_seconds on Gateway wall clock, received_utc, freshness), outdoor weather context, and active alert state.",
      parameters: {
        type: "object",
        additionalProperties: false,
        properties: {
          now_mono_ms: { type: "integer" },
        },
      },
      execute: (params) =>
        runWithStore((store) => {
          const p = safeParams(params);
          return store.getRoomState(p.now_mono_ms ?? null);
        }),
    },
    {
      name: "clawx_event_history",
      label: "claw-nx Event History",
      description: "Query deduplicated chronological QNX sensor, alert, acknowledgment, receipt, and snapshot events from the plugin-owned SQLite log.",
      parameters: {
        type: "object",
        additionalProperties: false,
        properties: {
          event_id: { type: "integer" },
          kind: { type: "string" },
          limit: { type: "integer" },
        },
      },
      execute: (params) =>
        runWithStore((store) => {
          const p = safeParams(params);
          return {
            events: store.getEventHistory({
              eventId: p.event_id ?? null,
              kind: p.kind ?? null,
              limit: p.limit ?? 50,
            }),
          };
        }),
    },
    {
      name: "clawx_explain_room",
      label: "claw-nx Explain Room",
      description:
        "Return grounded QNX room state (including office ESP8266EX DHT22 latest values, seq, and elapsed age) plus chronological evidence answering what happened in the room.",
      parameters: {
        type: "object",
        additionalProperties: false,
        properties: {
          now_mono_ms: { type: "integer" },
          limit: { type: "integer" },
        },
      },
      execute: (params) =>
        runWithStore((store) => {
          const p = safeParams(params);
          return store.explainRoom(p.now_mono_ms ?? null, p.limit ?? 25);
        }),
    },
  ];
}

function wrapToolForGateway(tool) {
  return {
    name: tool.name,
    label: tool.label,
    description: tool.description,
    parameters: tool.parameters,
    execute(arg0, arg1) {
      /* OpenClaw Gateway invokes execute(toolCallId: string, params: object) and expects AgentToolResult;
       * direct callers/tests invoke execute(params) and expect the plain JSON payload. */
      if (typeof arg0 === "string") {
        return asAgentToolResult(tool.execute(arg1));
      }
      return tool.execute(arg0);
    },
  };
}

export async function resolveOpenClawSendDurableMessageBatch(anchorCandidates = null) {
  if (!Array.isArray(anchorCandidates)) {
    try {
      const direct = await import("openclaw/plugin-sdk/channel-outbound");
      if (typeof direct?.sendDurableMessageBatch === "function") {
        return direct.sendDurableMessageBatch;
      }
    } catch {
      /* Fall back to resolving relative to the running OpenClaw installation. */
    }
  }
  const candidates = Array.isArray(anchorCandidates)
    ? anchorCandidates
    : [
        process.argv[1],
        ...(process.env.PATH || "")
          .split(path.delimiter)
          .filter(Boolean)
          .map((dir) => path.join(dir, "openclaw")),
      ];
  for (const candidate of candidates) {
    if (!candidate || typeof candidate !== "string") continue;
    try {
      if (!fs.existsSync(candidate)) continue;
      const real = fs.realpathSync(candidate);
      const req = createRequire(real);
      const resolved = req.resolve("openclaw/plugin-sdk/channel-outbound");
      const mod = await import(pathToFileURL(resolved).href);
      if (typeof mod?.sendDurableMessageBatch === "function") {
        return mod.sendDurableMessageBatch;
      }
    } catch {
      /* Try next candidate. */
    }
  }
  return null;
}

function readRepoDotenv(keys) {
  const envPath = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "../../.env");
  if (!fs.existsSync(envPath)) return null;
  const lines = fs.readFileSync(envPath, "utf8").split(/\r?\n/);
  for (const line of lines) {
    const s = line.trim();
    if (!s || s.startsWith("#") || !s.includes("=")) continue;
    const idx = s.indexOf("=");
    const k = s.slice(0, idx).trim();
    if (!keys.includes(k)) continue;
    const val = s.slice(idx + 1).trim().replace(/^(['"])(.*)\1$/, "$2");
    if (val) return val;
  }
  return null;
}

function buildEscalation(store, cfg, openclawContext = null) {
  if (cfg.escalation instanceof EscalationCoordinator) {
    return cfg.escalation;
  }
  if (cfg.escalation && typeof cfg.escalation === "object") {
    const liveDelivery = Boolean(
      cfg.escalation.liveDelivery ??
        (process.env.CLAWX_ESCALATION_LIVE === "1" || process.env.CLAWX_ESCALATION_LIVE === "true"),
    );
    const haBaseUrl = cfg.escalation.haBaseUrl ?? process.env.CLAWX_HA_URL ?? null;
    const haToken =
      cfg.escalation.haToken ??
      process.env.CLAWX_HA_TOKEN ??
      process.env.HOME_ASSISTANT_KEY ??
      (liveDelivery && haBaseUrl ? readRepoDotenv(["CLAWX_HA_TOKEN", "HOME_ASSISTANT_KEY"]) : null);
    return new EscalationCoordinator({
      store,
      discordTarget: process.env.CLAWX_DISCORD_TARGET || null,
      discordAccount: process.env.CLAWX_DISCORD_ACCOUNT || null,
      discordWebhookUrl: process.env.CLAWX_DISCORD_WEBHOOK_URL || null,
      haEntityId: process.env.CLAWX_HA_LIGHT_ENTITY || "light.penny_s_lamp",
      ...cfg.escalation,
      liveDelivery,
      haBaseUrl,
      haToken,
      openclawContext,
    });
  }
  return createEscalationFromEnv(store, process.env, openclawContext);
}

/* OpenClaw plugin entry point: binds plugin-owned SQLite store, registers grounded tools,
 * and starts the HTTP ingest/console server via api.registerService in full Gateway mode
 * (never binding ports during OpenClaw discovery/tool-discovery scans). */
export function register(api, options = {}) {
  if (api?.registrationMode && !["full", "discovery", "tool-discovery"].includes(api.registrationMode)) {
    return {};
  }

  /* In real OpenClaw Gateways, plugin config lives on api.pluginConfig while api.config is the global Gateway config. */
  const rawPluginCfg =
    api?.pluginConfig && typeof api.pluginConfig === "object"
      ? api.pluginConfig
      : api?.config && typeof api.config === "object" && !api.config.gateway
        ? api.config
        : {};
  const cfg = { ...rawPluginCfg, ...options };

  const isGatewayManaged = Boolean(api && typeof api.registerService === "function");
  const isDiscoveryOnly = Boolean(
    api?.registrationMode && api.registrationMode !== "full"
  );

  let store = cfg.store ?? null;
  let escalation = null;
  let server = null;

  const ensureStore = (stateDir = null) => {
    if (store) return store;
    const keyring = cfg.keyring ?? (cfg.keyringPath ? loadKeyring(cfg.keyringPath) : null);
    let dbPath = cfg.dbPath;
    if (!dbPath) {
      if (stateDir) {
        fs.mkdirSync(stateDir, { recursive: true });
        dbPath = path.join(stateDir, "claw-nx-adapter.sqlite");
      } else {
        dbPath = ":memory:";
      }
    } else if (dbPath !== ":memory:") {
      const resolved = expandHome(dbPath);
      fs.mkdirSync(path.dirname(resolved), { recursive: true });
      dbPath = resolved;
    }
    store = new AdapterStore({ dbPath, keyring });
    return store;
  };

  const tools = createTools(() => store || (cfg.dbPath ? ensureStore(null) : null));
  if (api && typeof api.registerTool === "function") {
    for (const tool of tools) {
      const wrapped = wrapToolForGateway(tool);
      api.registerTool(wrapped, { name: tool.name });
    }
  }

  if (isDiscoveryOnly) {
    return { store: null, tools, escalation: null, server: null, stop: async () => {} };
  }

  if (isGatewayManaged) {
    api.registerService({
      id: "claw-nx-adapter-http",
      async start(ctx) {
        const activeStore = ensureStore(ctx?.stateDir || null);
        const sendDurableMessageBatch = await resolveOpenClawSendDurableMessageBatch();
        const openclawContext = {
          gatewayConfig: ctx?.config ?? api?.config ?? null,
          sendDurableMessageBatch,
          logger: ctx?.logger ?? api?.logger ?? null,
        };
        escalation = buildEscalation(activeStore, cfg, openclawContext);

        const listenPort = Number.isInteger(cfg.listenPort) ? cfg.listenPort : 8787;
        const listenHost = cfg.listenHost || "0.0.0.0";
        if (cfg.startServer !== false && listenPort >= 0) {
          server = createAdapterServer({ store: activeStore, escalation });
          await new Promise((resolve, reject) => {
            server.once("error", reject);
            server.listen(listenPort, listenHost, () => {
              server.removeListener("error", reject);
              resolve();
            });
          });
          ctx?.logger?.info?.(
            `claw-nx-adapter listening on http://${listenHost}:${listenPort} (db=${activeStore.dbPath})`
          );
        }
      },
      async stop() {
        const srv = server;
        server = null;
        if (srv) {
          await new Promise((r) => srv.close(r));
        }
        const st = store;
        store = null;
        if (st) {
          st.close();
        }
      },
    });
    return { store, tools, escalation, server, stop: async () => {} };
  }

  /* Direct / unit-test invocation without Gateway service manager. */
  const activeStore = ensureStore(null);
  escalation = buildEscalation(activeStore, cfg, null);
  if (cfg.startServer !== false && Number.isInteger(cfg.listenPort) && cfg.listenPort >= 0) {
    const host = cfg.listenHost || "127.0.0.1";
    server = createAdapterServer({ store: activeStore, escalation });
    server.listen(cfg.listenPort, host);
  }

  const stop = async () => {
    if (server) {
      await new Promise((r) => server.close(r));
      server = null;
    }
    if (store) {
      store.close();
      store = null;
    }
  };

  return { store: activeStore, tools, escalation, server, stop };
}

export default {
  id: "claw-nx-adapter",
  name: "claw-nx QNX Device Adapter",
  description:
    "Plugin-owned SQLite projection, grounded query tools, OpenClaw-native escalations, and bounded Dex return path for QNX 8.0 home-device orchestration.",
  register,
};
