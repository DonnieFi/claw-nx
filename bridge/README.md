# bridge — OpenClaw Device Adapter (`claw-nx`)

Zero-dependency Node.js (>=22.5, verified on Node 26) OpenClaw adapter with plugin-owned SQLite persistence (`node:sqlite`), `protocol/v1` HMAC-SHA256 verification, replay deduplication, snapshot reconciliation, and grounded query tools.

## Ownership Boundaries
- **Plugin-owned SQLite only:** Stores device inventory, latest sensor state, incident status, and chronological event history in its own SQLite database file. Never touches OpenClaw internal database schemas.
- **No model call per sample:** Telemetry ingestion, deduplication, and snapshot reconciliation run purely deterministically over HTTP/JS without invoking an LLM.
- **QNX remains authoritative:** Adapter projects QNX state and history; an adapter outage never blocks local QNX alert decisions.

## Exposed OpenClaw Tools
- `clawx_device_inventory` — registered devices, `local_lan` vs. `wan` locality, freshness, and reachability.
- `clawx_room_state` — latest indoor readings, outdoor reading (`RobieandNorth`) + freshness (`fresh` | `stale` | `missing`), and active incident classification (`room_incident` | `weather` | `unknown`). Missing/stale outdoor is always `unknown`, never cooling.
- `clawx_event_history` — deduplicated chronological event log filterable by `event_id` or `kind`.
- `clawx_explain_room` — grounded evidence bundle answering *"What happened in that room?"* (readings, warnings, acknowledgments, escalations, recovery, outdoor context).

## Control Tower Console (`bridge/console/`)
- Served directly at `http://127.0.0.1:8787/` (companion web UI, zero build toolchain or external libraries).
- Strict projection of adapter state (`/api/state`, `/api/inventory`, `/api/history`): never runs a second rule engine.
- Displays room telemetry freshness, neighbor outdoor reading & freshness (`fresh` / `stale` / `missing`, never cooling), room-incident vs. weather classification, authoritative countdowns, separate Adapter / QNX / OpenClaw health pills (unreachable adapter marks QNX `UNKNOWN`, never falsely stopped), original SVG Lobster Dex portraits, and full `@media (prefers-reduced-motion: reduce)` + text/symbol severity support.

## Packaging, Clean Install & Extension Example
- See [docs/INSTALL.md](docs/INSTALL.md) for pinned runtime/OpenClaw versions, clean install/uninstall via [scripts/install.mjs](scripts/install.mjs), secrets exclusion rules, and tool schemas.
- See [examples/second-device/README.md](examples/second-device/README.md) for adding a second room sensor (`room.kitchen.dht11`) with zero core rule or adapter code changes.

## Running Tests & Standalone Server

```bash
node --test bridge/test/adapter.test.mjs bridge/test/console.test.mjs bridge/test/packaging.test.mjs
CLAWX_DB_PATH=/tmp/clawx-adapter.sqlite node bridge/src/server.mjs
```
