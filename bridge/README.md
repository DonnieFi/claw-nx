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

## Running Tests & Standalone Server

```bash
node --test bridge/test/adapter.test.mjs
CLAWX_DB_PATH=/tmp/clawx-adapter.sqlite node bridge/src/server.mjs
```
