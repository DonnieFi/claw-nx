# claw-nx Protocol Contract v1 (`1.0.0`)

Transport-independent device capability and message contract for the QNX 8.0 RTOS orchestrator (`claw-nx`).

- **Architecture assumption:** QNX 8.0 RTOS with bounded local IPC (`MAX_MESSAGE_BYTES = 2048`). No DDS/RTPS middleware is assumed or required.
- **Transport binding:** Intentionally deferred to device/adapter integration beads (`claw-nx-pxl.4`, `.5`, `.7`, `.15`, `.21`).
- **Camera scope:** `camera_metadata` is a schema-only extension example and is excluded from the hackathon demo implementation.
- **Outdoor weather provenance:** `outdoor_weather` models the neighbor Ambient Weather station `RobieandNorth` (Halifax North End), accessed only with the neighbor's permission. Runtime credentials live in a gitignored `.env` under `WEATHER_APP_KEY` and `WEATHER_STATION_KEY`; never store key values in tracked files.

## Local vs. WAN Dependencies

| Entity / Capability | Locality | Required for local control? | Notes |
| --- | --- | --- | --- |
| `esp8266_dht11` (`room.office.dht11`) | `local_lan` | Yes | Room temperature (°C) and humidity (%RH) |
| `claw_buoy` (`buoy.office`) | `local_lan` | Yes | AHT20 readings, direct alert display, touch ack |
| `light_actuator` (`actuator.office.light`) | `local_lan` | Yes | Direct local visual indicator without OpenClaw |
| `outdoor_weather` (`weather.robieandnorth`) | `wan` | No | Optional heat-vs-weather context; missing/stale never suppresses indoor rules |
| `openclaw_adapter` (`service.openclaw`) | `wan` | No | Escalations (Discord/HA), history queries, bounded personality |
| `camera_metadata` (`ext.camera.sample`) | `local_lan` | No (`extension_only`) | Schema extension example only; excluded from demo |

## Core Guarantees

1. **Bounded framing:** Serialized messages must not exceed `2048` bytes (matching QNX `resmgr_attr.msg_max_size`).
2. **Authenticated peers:** Every message carries `peer_id` and `auth` (`hmac-sha256` over canonical UTF-8 JSON with `ensure_ascii=false` and integer-normalized whole floats, excluding `auth.mac`, keyed by `key_id`). Peer identity must match `device_id` (or `adapter.<name>` for gateway/weather adapters, or `qnx.orchestrator` / authorized service for commands), and keyring entries may bind `allowed_entities` to block cross-entity spoofing.
3. **Boot-epoch sequence tracking:** Each sender reports `(boot_id, seq)`. Equal `seq` in the same `boot_id` is a duplicate; lower `seq` is out-of-order; a new `boot_id` with `seq == 1` is a valid reboot.
4. **Freshness & silence:** Observations expire after `freshness_ttl_ms` on `CLOCK_MONOTONIC`. Silence or missing readings evaluate to `unavailable` and **never** count as cooling. Outdoor weather follows the exact same duplicate, out-of-order, and silence rules as room sensors.
5. **Command expiry & receipts:** Commands carry `event_id`, `revision`, `expires_mono_ms`, and `idempotency_key`. Expired or superseded commands are rejected. Application receipts (`stage: "applied"`) are distinct from transport delivery (`stage: "received"`).
6. **Reconnect snapshots:** `state_snapshot` reconciles authoritative state and ordered history with `suppress_obsolete_urgent: true` so replayed events do not trigger obsolete flashes or alerts.

## Running Validation

```bash
python3 -m unittest discover -s protocol/v1 -v
python3 protocol/v1/validator.py --check
```
