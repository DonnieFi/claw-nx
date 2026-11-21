#!/usr/bin/env node
import fs from "node:fs";
import http from "node:http";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { loadKeyring } from "./auth.mjs";
import { createEscalationFromEnv } from "./escalation.mjs";
import { AdapterStore } from "./store.mjs";
import { createTools } from "./tools.mjs";

const MAX_BODY_BYTES = 8192;
const HERE = path.dirname(fileURLToPath(import.meta.url));
const CONSOLE_DIR = fs.realpathSync(path.resolve(HERE, "../console"));
const MIME_TYPES = {
  ".html": "text/html; charset=utf-8",
  ".css": "text/css; charset=utf-8",
  ".mjs": "text/javascript; charset=utf-8",
  ".svg": "image/svg+xml",
  ".json": "application/json; charset=utf-8",
};

function sendJson(res, statusCode, body) {
  const payload = JSON.stringify(body);
  res.writeHead(statusCode, {
    "content-type": "application/json; charset=utf-8",
    "content-length": Buffer.byteLength(payload),
    "x-content-type-options": "nosniff",
  });
  res.end(payload);
}

function serveConsoleAsset(res, relPath) {
  let decoded;
  try {
    decoded = decodeURIComponent(relPath);
  } catch {
    return sendJson(res, 400, { error: "bad_path" });
  }
  if (decoded.includes("\0") || decoded.includes("..") || decoded.startsWith("/") || decoded.includes("\\")) {
    return sendJson(res, 403, { error: "forbidden" });
  }
  const candidate = path.resolve(CONSOLE_DIR, decoded);
  if (candidate !== CONSOLE_DIR && !candidate.startsWith(CONSOLE_DIR + path.sep)) {
    return sendJson(res, 403, { error: "forbidden" });
  }
  if (!fs.existsSync(candidate)) {
    return sendJson(res, 404, { error: "not_found" });
  }
  const real = fs.realpathSync(candidate);
  if (real !== CONSOLE_DIR && !real.startsWith(CONSOLE_DIR + path.sep)) {
    return sendJson(res, 403, { error: "forbidden" });
  }
  if (!fs.statSync(real).isFile()) {
    return sendJson(res, 404, { error: "not_found" });
  }
  const ext = path.extname(real);
  const contentType = MIME_TYPES[ext] || "application/octet-stream";
  const body = fs.readFileSync(real);
  res.writeHead(200, {
    "content-type": contentType,
    "content-length": body.length,
    "cache-control": "no-store",
    "x-content-type-options": "nosniff",
  });
  res.end(body);
}

function parseNowMonoParam(url) {
  if (!url.searchParams.has("now_mono_ms")) {
    return { ok: true, value: null };
  }
  const raw = url.searchParams.get("now_mono_ms");
  if (!/^\d+$/.test(raw)) {
    return { ok: false, error: "invalid_now_mono_ms" };
  }
  const num = Number(raw);
  if (!Number.isSafeInteger(num) || num < 0) {
    return { ok: false, error: "invalid_now_mono_ms" };
  }
  return { ok: true, value: num };
}

function readJsonBody(req) {
  return new Promise((resolve, reject) => {
    let bytes = 0;
    const chunks = [];
    req.on("data", (chunk) => {
      bytes += chunk.length;
      if (bytes > MAX_BODY_BYTES) {
        reject(Object.assign(new Error("body_too_large"), { statusCode: 413 }));
        req.destroy();
        return;
      }
      chunks.push(chunk);
    });
    req.on("end", () => {
      try {
        const text = Buffer.concat(chunks).toString("utf8").trim();
        resolve(text ? JSON.parse(text) : {});
      } catch {
        reject(Object.assign(new Error("invalid_json"), { statusCode: 400 }));
      }
    });
    req.on("error", reject);
  });
}

export function createAdapterServer({ store, escalation = null }) {
  const tools = new Map(createTools(store).map((t) => [t.name, t]));

  return http.createServer(async (req, res) => {
    try {
      let url;
      try {
        url = new URL(req.url || "/", "http://127.0.0.1");
      } catch {
        return sendJson(res, 400, { error: "invalid_url" });
      }

      const nowParam = parseNowMonoParam(url);
      if (!nowParam.ok) {
        return sendJson(res, 400, { error: nowParam.error });
      }
      const nowMonoMs = nowParam.value;

      if (req.method === "GET" && (url.pathname === "/" || url.pathname === "/console" || url.pathname === "/console/")) {
        return serveConsoleAsset(res, "index.html");
      }
      if (req.method === "GET" && url.pathname.startsWith("/console/")) {
        return serveConsoleAsset(res, url.pathname.slice("/console/".length));
      }
      if (req.method === "GET" && url.pathname === "/health") {
        return sendJson(res, 200, { ok: true, adapter: "claw-nx-adapter", authority: "qnx" });
      }
      if (req.method === "POST" && url.pathname === "/ingest") {
        const msg = await readJsonBody(req);
        const result = store.ingest(msg, nowMonoMs);
        if (escalation && result.status === "accepted") {
          result.escalation = await escalation.handleIngest(msg, result, nowMonoMs);
        }
        const code = result.status === "rejected" ? 400 : 200;
        return sendJson(res, code, result);
      }
      if (req.method === "GET" && url.pathname === "/api/escalations") {
        return sendJson(res, 200, { deliveries: escalation ? escalation.getDeliveries() : [] });
      }
      if (req.method === "GET" && url.pathname === "/api/inventory") {
        return sendJson(res, 200, { devices: store.getDeviceInventory(nowMonoMs) });
      }
      if (req.method === "GET" && url.pathname === "/api/state") {
        return sendJson(res, 200, store.getRoomState(nowMonoMs));
      }
      if (req.method === "GET" && url.pathname === "/api/history") {
        const eventId = url.searchParams.get("event_id");
        const kind = url.searchParams.get("kind");
        const limit = url.searchParams.get("limit");
        return sendJson(res, 200, {
          events: store.getEventHistory({
            eventId: eventId !== null && /^\d+$/.test(eventId) ? Number(eventId) : null,
            kind,
            limit: limit !== null && /^\d+$/.test(limit) ? Number(limit) : 50,
          }),
        });
      }
      if (req.method === "GET" && url.pathname === "/api/explain") {
        const limit = url.searchParams.get("limit");
        return sendJson(res, 200, store.explainRoom(nowMonoMs, limit !== null && /^\d+$/.test(limit) ? Number(limit) : 25));
      }
      if (req.method === "POST" && url.pathname.startsWith("/api/tools/")) {
        const name = url.pathname.slice("/api/tools/".length);
        const tool = tools.get(name);
        if (!tool) {
          return sendJson(res, 404, { error: `unknown_tool:${name}` });
        }
        const params = await readJsonBody(req);
        if (!params || typeof params !== "object" || Array.isArray(params)) {
          return sendJson(res, 400, { error: "invalid_params" });
        }
        return sendJson(res, 200, tool.execute(params));
      }
      return sendJson(res, 404, { error: "not_found" });
    } catch (err) {
      return sendJson(res, err.statusCode || 500, { error: err.message || "internal_error" });
    }
  });
}

const isMain = process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url);
if (isMain) {
  const dbPath = process.env.CLAWX_DB_PATH || "/tmp/clawx-adapter.sqlite";
  const keyring = process.env.CLAWX_KEYRING_PATH ? loadKeyring(process.env.CLAWX_KEYRING_PATH) : null;
  const host = process.env.CLAWX_HOST || "127.0.0.1";
  const port = Number(process.env.CLAWX_PORT || "8787");
  const store = new AdapterStore({ dbPath, keyring });
  const escalation = createEscalationFromEnv(store);
  const server = createAdapterServer({ store, escalation });
  server.listen(port, host, () => {
    console.log(`claw-nx adapter listening on http://${host}:${port} (db=${dbPath})`);
  });
}
