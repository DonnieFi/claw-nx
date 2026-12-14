# bridge — OpenClaw Device Adapter (`claw-nx`)

Zero-dependency Node.js (`>=22.5`, verified on Node 26) OpenClaw plugin with plugin-owned SQLite persistence (`node:sqlite`), `protocol/v1` HMAC-SHA256 verification, replay deduplication, snapshot reconciliation, Bernie-only live escalation routing, and an offline 7-tab Control Tower Console & judge hub.

## Ownership Boundaries
- **Plugin-owned SQLite only:** Stores device inventory, latest sensor state, incident status, and chronological event history in its own SQLite database file. Never touches OpenClaw internal database schemas.
- **No model call per sample:** Telemetry ingestion, deduplication, and snapshot reconciliation run purely deterministically over HTTP/JS without invoking an LLM.
- **QNX remains authoritative:** Adapter projects QNX state and history; an adapter outage never blocks local QNX alert decisions or Buoy touch acknowledgments.
- **Hardened live delivery (`openclaw/bernie` only):** When `liveDelivery: true`, all live Discord and Home Assistant actions route exclusively through `openclaw/bernie`. The adapter refuses live delivery if any configured peer uses missing keys or known tracked fixture secrets.

## Exposed OpenClaw Tools
- `clawx_device_inventory` — registered devices, `local_lan` vs. `wan` locality, freshness, and reachability.
- `clawx_room_state` — latest indoor readings, outdoor reading (Downtown Halifax) + freshness (`fresh` | `stale` | `missing`), and active incident classification (`room_incident` | `weather` | `unknown`). Missing/stale outdoor is always `unknown`, never cooling.
- `clawx_event_history` — deduplicated chronological event log filterable by `event_id` or `kind`.
- `clawx_explain_room` — grounded evidence bundle answering *"What happened in that room?"* (readings, warnings, acknowledgments, escalations, recovery, outdoor context).

## Control Tower Console & 7-Tab Offline Hub (`bridge/console/`)
- Served 100% offline directly at `http://127.0.0.1:8787/` with zero build toolchain or external CDNs:
  - `/console/` (Live Control Tower Console), `/storyboard.html`, `/codelab.html`, `/qnx-tech.html`, `/fault-matrix.html`, `/overview.html`, and `/readiness.html`.
- Strict projection of adapter state (`/api/state`, `/api/inventory`, `/api/history`, `/api/escalations`): never runs a second rule engine.
- Displays room telemetry freshness, Downtown Halifax outdoor reading & freshness (`fresh` / `stale` / `missing`, never cooling), room-incident vs. weather classification, authoritative countdowns, separate Adapter / QNX / OpenClaw health pills (unreachable adapter marks QNX `UNKNOWN`, never falsely stopped), original SVG Lobster **Dex** portraits, and full `@media (prefers-reduced-motion: reduce)` + text/symbol severity support.

## Packaging, Clean Install & Extension Example
- See [docs/INSTALL.md](docs/INSTALL.md) for pinned runtime/OpenClaw versions, atomic clean install/uninstall via [scripts/install.mjs](scripts/install.mjs) (with symlink rejection and automatic secrets/DB exclusion), and tool schemas.
- See [examples/second-device/README.md](examples/second-device/README.md) for adding a second room sensor (`room.kitchen.dht11`) with zero core rule or adapter code changes.

## Running Tests & Standalone Server

```bash
# Adapter, escalation, console & clean-install suites (16/16, 85.53% line coverage)
npm --prefix bridge test
npm --prefix bridge run test:coverage

# Isolated Tear 0.3.1 property-based test suite (200 cases/property)
npm --prefix tests/tear ci --ignore-scripts --omit=optional
npm --prefix tests/tear test

# Standalone Control Tower Console & offline hub
CLAWX_DB_PATH=/tmp/clawx-adapter.sqlite \
CLAWX_KEYRING_PATH=protocol/v1/fixtures/test_keyring.json \
node bridge/src/server.mjs
```
