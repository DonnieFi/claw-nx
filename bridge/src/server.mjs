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
const BUNDLED_DOCS = path.resolve(HERE, "../hub-docs");
const DOCS_DIR = fs.existsSync(BUNDLED_DOCS) ? BUNDLED_DOCS : path.resolve(HERE, "../../docs");

const HUB_TABS = [
  { href: "/console/", label: "1. Logic Flowchart Console (Live)" },
  { href: "/storyboard.html", label: "2. Storyboard (2:45 Demo)", md: "storyboard.md", title: "claw-nx — Storyboard & Judging Evidence Map" },
  { href: "/codelab.html", label: "3. QNX 8.0 Codelab", md: "codelab-qnx-slow-fetch-vs-rule.md", title: "claw-nx — QNX 8.0 Codelab" },
  { href: "/qnx-tech.html", label: "4. QNX Technologies", md: "qnx-technologies.md", title: "claw-nx — Best Use of QNX-Specific Technologies" },
  { href: "/fault-matrix.html", label: "5. 7-Scenario Fault Matrix", md: "fault-matrix-report.md", title: "claw-nx — QNX 8.0 Timing & Continuity Fault Matrix" },
  { href: "/overview.html", label: "6. Bead Progress Graph" },
  { href: "/readiness.html", label: "7. Readiness review", md: "readiness-review.md", title: "claw-nx — Readiness review" },
];

function renderHubNavHtml(activeHref) {
  const links = HUB_TABS.map(
    (t) => `<a href="${t.href}" class="hub-link${t.href === activeHref ? " active" : ""}">${t.label}</a>`
  ).join("");
  return `<nav class="hub-nav" aria-label="Demo hub views"><span class="hub-nav-label">CLAW-NX DEMO VIEWS:</span>${links}</nav>`;
}

function escapeHtml(text) {
  return String(text ?? "")
    .replaceAll("&", "&amp;")
    .replaceAll("<", "&lt;")
    .replaceAll(">", "&gt;")
    .replaceAll('"', "&quot;")
    .replaceAll("'", "&#39;");
}

function renderInlineMarkdown(line) {
  const tokens = [];
  const withCode = escapeHtml(line).replace(/`([^`]+)`/g, (_, code) => {
    const id = `\u0000C${tokens.length}\u0000`;
    tokens.push(`<code>${code}</code>`);
    return id;
  });
  let out = withCode
    .replace(/\[([^\]]+)\]\((https?:\/\/[^)\s]+|[^)\s]+)\)/g, (_, label, href) => {
      const page = HUB_TABS.find((tab) => tab.md === href);
      const safeHref = /^javascript:/i.test(href) ? "#" : (page?.href ?? href);
      const ext = /^https?:\/\//i.test(safeHref) ? ' target="_blank" rel="noopener"' : "";
      return `<a href="${safeHref}"${ext}>${label}</a>`;
    })
    .replace(/\*\*([^*]+)\*\*/g, "<strong>$1</strong>")
    .replace(/(^|[^*])\*([^*]+)\*(?!\*)/g, "$1<em>$2</em>");
  for (let i = 0; i < tokens.length; i += 1) {
    out = out.replace(`\u0000C${i}\u0000`, tokens[i]);
  }
  return out;
}

/* Zero-dependency server-side Markdown renderer so hub docs (/codelab.html, /storyboard.html, etc.)
 * render cleanly 100% offline with zero CDN dependencies and zero raw script injection. */
export function renderMarkdownToHtml(markdown) {
  const lines = String(markdown ?? "").replace(/\r\n/g, "\n").split("\n");
  const out = [];
  let i = 0;

  while (i < lines.length) {
    const line = lines[i];
    if (!line.trim()) {
      i += 1;
      continue;
    }
    const fenceMatch = line.match(/^```([\w-]*)\s*$/);
    if (fenceMatch) {
      const lang = escapeHtml(fenceMatch[1] || "text");
      const codeLines = [];
      i += 1;
      while (i < lines.length && !lines[i].startsWith("```")) {
        codeLines.push(escapeHtml(lines[i]));
        i += 1;
      }
      if (i < lines.length) i += 1;
      out.push(`<pre class="code-block" data-lang="${lang}"><code>${codeLines.join("\n")}</code></pre>`);
      continue;
    }
    if (/^---+\s*$/.test(line)) {
      out.push("<hr />");
      i += 1;
      continue;
    }
    const hMatch = line.match(/^(#{1,4})\s+(.*)$/);
    if (hMatch) {
      const level = hMatch[1].length;
      out.push(`<h${level}>${renderInlineMarkdown(hMatch[2])}</h${level}>`);
      i += 1;
      continue;
    }
    if (line.trimStart().startsWith(">")) {
      const bq = [];
      while (i < lines.length && lines[i].trimStart().startsWith(">")) {
        bq.push(lines[i].trimStart().replace(/^>\s?/, ""));
        i += 1;
      }
      out.push(`<blockquote>${bq.map(renderInlineMarkdown).join("<br />")}</blockquote>`);
      continue;
    }
    if (
      line.includes("|") &&
      i + 1 < lines.length &&
      /^\s*\|?\s*:?-{3,}:?\s*(\|\s*:?-{3,}:?\s*)+\|?\s*$/.test(lines[i + 1])
    ) {
      const splitRow = (row) =>
        row
          .trim()
          .replace(/^\|/, "")
          .replace(/\|$/, "")
          .split("|")
          .map((c) => c.trim());
      const headers = splitRow(line);
      i += 2;
      const rows = [];
      while (i < lines.length && lines[i].includes("|") && lines[i].trim()) {
        rows.push(splitRow(lines[i]));
        i += 1;
      }
      const thead = `<thead><tr>${headers.map((h) => `<th>${renderInlineMarkdown(h)}</th>`).join("")}</tr></thead>`;
      const tbody = `<tbody>${rows
        .map((r) => `<tr>${r.map((c) => `<td>${renderInlineMarkdown(c)}</td>`).join("")}</tr>`)
        .join("")}</tbody>`;
      out.push(`<table>${thead}${tbody}</table>`);
      continue;
    }
    if (/^\s*[-*]\s+/.test(line)) {
      const items = [];
      while (i < lines.length && /^\s*[-*]\s+/.test(lines[i])) {
        items.push(`<li>${renderInlineMarkdown(lines[i].replace(/^\s*[-*]\s+/, ""))}</li>`);
        i += 1;
      }
      out.push(`<ul>${items.join("")}</ul>`);
      continue;
    }
    if (/^\s*\d+\.\s+/.test(line)) {
      const items = [];
      while (i < lines.length && /^\s*\d+\.\s+/.test(lines[i])) {
        items.push(`<li>${renderInlineMarkdown(lines[i].replace(/^\s*\d+\.\s+/, ""))}</li>`);
        i += 1;
      }
      out.push(`<ol>${items.join("")}</ol>`);
      continue;
    }
    const para = [];
    while (
      i < lines.length &&
      lines[i].trim() &&
      !/^(#{1,4}\s+|```|---+\s*$|>\s?|\s*[-*]\s+|\s*\d+\.\s+)/.test(lines[i])
    ) {
      para.push(renderInlineMarkdown(lines[i]));
      i += 1;
    }
    out.push(`<p>${para.join(" ")}</p>`);
  }
  return out.join("\n");
}

function serveHubDocPage(res, pathname) {
  if (pathname === "/overview.html") {
    const ovPath = path.join(DOCS_DIR, "overview.html");
    if (!fs.existsSync(ovPath)) return sendJson(res, 404, { error: "not_found" });
    let html = fs.readFileSync(ovPath, "utf8");
    const navSnippet = `
      <style>
        .hub-nav { display:flex; flex-wrap:wrap; align-items:center; gap:8px; padding:10px 14px; background:#060a08; border:1px solid #284232; margin:10px auto 14px; max-width:1420px; font-family:ui-monospace,monospace; }
        .hub-nav-label { font-size:12px; font-weight:900; color:#ffb000; letter-spacing:0.08em; margin-right:4px; }
        .hub-link { color:#38efdb; text-decoration:none; font-size:12px; font-weight:700; padding:4px 10px; border:1px solid #284232; background:#101913; }
        .hub-link:hover { border-color:#4af626; color:#4af626; }
        .hub-link.active { background:#4af626; color:#050806; border-color:#4af626; font-weight:900; }
      </style>
      ${renderHubNavHtml("/overview.html")}
    `;
    html = html.replace(/<body[^>]*>/i, (m) => m + navSnippet);
    const buf = Buffer.from(html, "utf8");
    res.writeHead(200, {
      "content-type": "text/html; charset=utf-8",
      "content-length": buf.length,
      "cache-control": "no-store",
      "x-content-type-options": "nosniff",
    });
    return res.end(buf);
  }

  const tab = HUB_TABS.find((t) => t.href === pathname && t.md);
  if (!tab) return false;
  const mdPath = path.join(DOCS_DIR, tab.md);
  if (!fs.existsSync(mdPath)) return sendJson(res, 404, { error: "not_found" });
  const rawMd = fs.readFileSync(mdPath, "utf8");
  const renderedHtml = renderMarkdownToHtml(rawMd);

  const docHtml = `<!doctype html>
<html lang="en">
<head>
  <meta charset="utf-8" />
  <meta name="viewport" content="width=device-width, initial-scale=1" />
  <title>${escapeHtml(tab.title)}</title>
  <link rel="stylesheet" href="/console/styles.css" />
  <style>
    .doc-panel { background: var(--panel); border: 2px solid var(--border); padding: 1.25rem 1.75rem 2.5rem; line-height: 1.65; font-size: 14px; }
    .doc-panel h1 { color: var(--phosphor); border-bottom: 2px solid var(--border); padding-bottom: 0.45rem; font-size: 1.35rem; }
    .doc-panel h2 { color: var(--amber); border-bottom: 1px solid var(--border); padding-bottom: 0.3rem; margin-top: 1.6rem; font-size: 1.1rem; }
    .doc-panel h3 { color: var(--cyan); margin-top: 1.1rem; font-size: 0.96rem; }
    .doc-panel table { width: 100%; border-collapse: collapse; margin: 1rem 0; background: #070c09; font-size: 0.85rem; }
    .doc-panel th, .doc-panel td { border: 1px solid var(--border); padding: 0.55rem 0.7rem; text-align: left; vertical-align: top; }
    .doc-panel th { background: #0c1710; color: var(--amber); }
    .doc-panel code { background: #070c09; color: var(--amber); padding: 2px 5px; border: 1px solid var(--border); }
    .doc-panel pre.code-block { background: #050907; border: 1px solid var(--border); padding: 0.8rem 1rem; overflow-x: auto; line-height: 1.45; }
    .doc-panel pre.code-block code { border: none; padding: 0; background: transparent; color: var(--fg); }
    .doc-panel a { color: var(--cyan); }
    .doc-panel hr { border: none; border-top: 1px solid var(--border); margin: 1.4rem 0; }
    .doc-panel blockquote { border-left: 3px solid var(--amber); margin: 0.8rem 0; padding: 0.5rem 0.9rem; background: #070c09; color: var(--fg); }
  </style>
</head>
<body>
  <div class="crt-frame">
    ${renderHubNavHtml(pathname)}
    <div class="doc-panel">
      <div id="rendered">${renderedHtml}</div>
    </div>
  </div>
</body>
</html>`;
  const buf = Buffer.from(docHtml, "utf8");
  res.writeHead(200, {
    "content-type": "text/html; charset=utf-8",
    "content-length": buf.length,
    "cache-control": "no-store",
    "x-content-type-options": "nosniff",
  });
  return res.end(buf);
}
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
    if (!store.keyring && !["127.0.0.1", "::1", "::ffff:127.0.0.1"].includes(req.socket.remoteAddress)) {
      return sendJson(res, 403, { error: "simulation_requires_loopback" });
    }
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
      if (req.method === "GET" && HUB_TABS.some((tab) => tab.href === url.pathname && (tab.md || tab.href === "/overview.html"))) {
        return serveHubDocPage(res, url.pathname);
      }
      if (req.method === "GET" && url.pathname === "/health") {
        return sendJson(res, 200, { ok: true, adapter: "claw-nx-adapter", authority: "qnx" });
      }
      if (req.method === "POST" && url.pathname === "/ingest") {
        if (escalation?.liveDelivery && nowMonoMs !== null) {
          return sendJson(res, 400, { error: "virtual_clock_disabled_for_live_ingest" });
        }
        const msg = await readJsonBody(req);
        const result = store.ingest(msg, nowMonoMs);
        if (escalation && (result.status === "accepted" || result.status === "reconciled")) {
          result.escalation = await escalation.handleIngest(msg, result, nowMonoMs);
        }
        if (msg?.kind === "actuator_command" || (msg?.kind === "state_snapshot" && result.escalation?.cleared)) {
          console.log(
            `[claw-nx] /ingest ${msg.kind}:${msg.action || "snapshot"} status=${result.status} esc=${JSON.stringify(
              result.escalation ? { dispatched: result.escalation.dispatched, cleared: result.escalation.cleared, mode: result.escalation.mode, reason: result.escalation.reason } : null,
            )}`,
          );
        }
        const code = result.status === "rejected" ? 400 : 200;
        return sendJson(res, code, result);
      }
      if (req.method === "GET" && url.pathname === "/api/escalations") {
        return sendJson(res, 200, {
          deliveries: escalation ? escalation.getDeliveries() : [],
          clears: escalation ? escalation.getClears() : [],
          config: escalation
            ? {
                live_delivery: escalation.liveDelivery,
                agent_model: escalation.agentModel,
                bernie_route: escalation.hasBernieRoute(),
                ha_entity_id: escalation.haEntityId,
                discord_account: escalation.discordAccount,
                lamp_active: escalation.lampActiveByEscalation,
              }
            : null,
        });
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
