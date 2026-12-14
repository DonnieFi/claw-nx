# Live OpenClaw Gateway End-to-End Physical Sensor Trace

- **Date:** 2026-11-22
- **OpenClaw Gateway Version:** `OpenClaw 2026.11.5 (e474acd)` (`openclaw-gateway.service`, port `18789`, plugin `claw-nx-adapter` enabled at `/mnt/adata/opt/claw-nx/bridge/src/tools.mjs`)
- **QNX Target:** QNX 8.0 x86_64 QEMU guest (`192.168.122.158`, `target_caveat=QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT`)
- **Physical Sensor:** ESP8266EX + DHT22 (`192.168.1.78`, `device_id=esp8266.office.1`, `entity_id=room.office.dht11`)
- **Session / Run:** `agent=main`, `sessionId=claw-nx-live-trace-1`, `runId=ee15d805-07d0-490c-862b-258e01d06e02`

## Hop-by-Hop Verification (`seq=4163`)

| Hop | Component | Wall / Log Timestamp | Verified Fields |
| --- | --- | --- | --- |
| 1 | Physical ESP8266EX + DHT22 (`192.168.1.78` UDP -> pure UDP relay -> QNX `:41234`) | `2026-11-22T23:52:18.121Z` (host `deba`) | `device_id=esp8266.office.1`, `boot_id=esp-51c717-a2ca4c7f`, `seq=4163`, `temp_c=23`, `humidity_pct=50`, `quality=ok`, `observed_utc=1970-01-01T05:49:54Z` |
| 2 | QNX 8.0 `clawx_daemon_x86_64` (`slog2` `obs_rx` + `obs_fwd` from `io_worker` prio `9r` -> `http://192.168.122.1:8787/ingest`) | `23:52:17.396` -> `23:52:17.400` (QNX guest clock, `-725 ms` vs host) | `obs_rx scope=indoor boot=esp-51c717-a2ca4c7f seq=4163 temp_mc=23000 q=0`, `obs_fwd seq=4163 http=200` |
| 3 | OpenClaw plugin-owned SQLite (`~/.openclaw/state/claw-nx-adapter.sqlite`, served by `openclaw-gateway` PID `4050185`) | `received_utc=2026-11-22T23:52:18.122Z` (`+1 ms` vs Hop 1) | `events.id=2784`, `dedupe_key=obs:room.office.dht11:esp-51c717-a2ca4c7f:4163`, `device_id=esp8266.office.1`, `seq=4163`, `readings={"humidity_pct":50,"temp_c":23}` |
| 4 | OpenClaw Gateway dynamic tool call (`clawx_room_state`) | `server_utc=2026-11-22T23:52:22.907Z` (`130 ms` call duration) | `device_id=esp8266.office.1`, `boot_id=esp-51c717-a2ca4c7f`, `seq=4163`, `temp_c=23`, `humidity_pct=50`, `age_ms=4785`, `age_seconds=4.8`, `freshness=fresh` |
| 5 | OpenClaw conversational answer (`agent=main`) | `2026-11-22T23:52:24.627Z` | Reported `23°C`, `50% humidity`, `4.8 seconds old`, `fresh` |

### Cross-Clock Age Check

- **ESP8266 clock:** unsynced epoch uptime (`1970-01-01T05:49:54Z`, `observed_mono_ms=20994090`).
- **QNX 8.0 guest clock:** ~725 ms behind host `deba` (`23:52:17.396` vs `23:52:18.121Z`).
- **Gateway host wall elapsed:** `2026-11-22T23:52:22.907Z - 2026-11-22T23:52:18.122Z = 4.785 s` (`4785 ms`, rounded to `4.8 s` by `clawx_room_state` using `age_basis=gateway_host_wall_elapsed_plus_pre_ingest_mono`).
- **Elapsed vs Hop 1 sensor UDP capture:** `23:52:22.907Z - 23:52:18.121Z = 4.786 s` (within `1 ms`).

## Redacted Transcript

**User (`gateway-owner`):**
> What did the office ESP8266 last report, and how old is that reading?

**Tool Call (`openclaw.clawx_room_state`):**
```json
{}
```

**Tool Result (`clawx_room_state`, redacted — no secrets/MACs):**
```json
{
  "authority": "qnx",
  "server_utc": "2026-11-22T23:52:22.907Z",
  "indoor_sensors": [
    {
      "entity_id": "room.office.dht11",
      "device_id": "esp8266.office.1",
      "locality": "local_lan",
      "boot_id": "esp-51c717-a2ca4c7f",
      "seq": 4163,
      "freshness": "fresh",
      "freshness_ttl_ms": 30000,
      "age_ms": 4785,
      "age_seconds": 4.8,
      "age_basis": "gateway_host_wall_elapsed_plus_pre_ingest_mono",
      "counts_as_cooling": false,
      "readings": {
        "humidity_pct": 50,
        "temp_c": 23
      },
      "units": {
        "humidity_pct": "%RH",
        "temp_c": "degC"
      },
      "observed_mono_ms": 20994090,
      "observed_utc": "1970-01-01T05:49:54Z",
      "received_utc": "2026-11-22T23:52:18.122Z"
    }
  ],
  "outdoor_context": {
    "entity_id": "outdoor.halifax.downtown",
    "locality": "wan",
    "status": "missing",
    "counts_as_cooling": false,
    "readings": null,
    "observed_mono_ms": null,
    "observed_utc": null
  },
  "heat_classification": "none",
  "active_incident": null,
  "response_status": {
    "local_receipt": null,
    "upstream_escalation": null
  },
  "reconcile": {
    "qnx_boot_id": "qnx-boot-316456989-1795377348",
    "snapshot_seq": 1,
    "outbox_watermark": 0
  }
}
```

**Assistant (`main`):**
> The office ESP8266 last reported **23°C and 50% humidity**. The reading was **4.8 seconds old** when checked and was marked fresh.

---

## Narrow Bounded Dex Return Path Proof (Gap 2)

- **Components:** Real OpenClaw Gateway (`OpenClaw 2026.11.5 (e474acd)`, `agent=main`, `sessionId=claw-nx-dex-return-1`), real QNX 8.0 `clawx_daemon_x86_64` (`192.168.122.158`, `target_caveat=QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT`), and **physical Office Buoy** (`192.168.1.190:41236`, `esp-openclaw-node` preserved).
- **Trigger caveat:** `WARNING_1` (`event_id=1, revision=1`) was triggered with 3 signed **simulated** `27.5°C` frames (`boot_id=sim-gap2-dex-2`) while `--light-backend` remained disabled so no lamp was actuated.

| Stage | Timestamp (UTC) | Verified Result |
| --- | --- | --- |
| Immediate local alert (independent of generation) | `2026-11-23T00:20:31.107Z` -> `.121Z` (`14 ms` RTT) | QNX dispatched `display_alert` (`ev=1 rev=1`) to physical Office Buoy `192.168.1.190:41236`; Buoy returned signed `command_receipt` (`stage=applied, reason=display_alert`) before OpenClaw generation started. |
| Real OpenClaw Dex line generation | `10,480 ms` (`11,710 ms` since trigger, within QNX `15 s` monotonic deadline) | Generated bounded ASCII line: `Lobster Dex warning: Office heat alert active at 27.5C.` |
| Accepted narrow return (`OpenClaw -> QNX -> Physical Buoy`) | `2026-11-23T00:20:42.315Z` -> `.344Z` (`29 ms` RTT) | QNX validated HMAC, active alert, `event_id=1`, `revision=1`, and `expires_utc` (`slog2`: `personality_accepted rev=1`, `/dev/clawx`: `personality_accepted=1`); forwarded `display_personality` (`819 B`) to physical Office Buoy; Buoy displayed the line and returned signed `command_receipt` (`stage=applied, reason=display_personality`). |
| Rejected stale revision (`req_ev=1, req_rev=99`) | `00:20:42.533` (QNX `slog2`) | QNX logged `personality_rejected req_ev=1 req_rev=99 active_ev=1 active_rev=1`; **0 packets** sent to Buoy. |
| Rejected expired/late (`exp_utc=00:19:48Z`) | `00:20:42.833` (QNX `slog2`) | QNX logged `personality_rejected req_ev=1 req_rev=1 ... exp_utc=2026-11-23T00:19:48Z`; `/dev/clawx`: `personality_rejected=2`; **0 packets** sent to Buoy. |

---

## OpenClaw Escalation (Gap 1 — Connector Check, 2026-11-23)

The adapter still keeps `liveDelivery: false`, so a QNX ingest does not send Discord or actuate the lamp by itself. The authorized live send was one curl to the Gateway agent, which used the connectors OpenClaw already has.

- **Request:** `POST http://127.0.0.1:18789/v1/chat/completions` with model `openclaw/bernie` and session `agent:bernie:claw-nx-pxl8-connector-check`.
- **Discord message connector:** account `bernie`, target `channel:1546554930553299055` (`#shoptalk`). `openclaw message read --message-id 1574560981177204747` returned that id from channel `1546554930553299055`, author Family Bot (`1495495922308874350`), timestamp `2026-11-23T23:03:11.841Z`, body: `claw-nx escalation check: the OpenClaw agent sent this through the Discord connector. Penny's lamp should breathe. This is a path check, not a room fault.`
- **Home Assistant connector:** Bernie curled `POST /api/services/light/turn_on` for `light.penny_s_lamp` with `effect: "breathe"` using the existing `HOME_ASSISTANT_KEY`. HTTP 200. A follow-up state read showed the lamp on, brightness 255, `effect` null, and `breathe` present in `effect_list`. Donnie accepted the lamp result.
- **In-process path kept for mocks:** `bridge/src/tools.mjs` and `bridge/src/escalation.mjs` can call `sendDurableMessageBatch` and the Home Assistant REST service when `liveDelivery` is on. Host tests cover that path with non-delivering mocks. It is not what sent the 2026-11-23 message.
- **Discord channel facts (`OpenClaw 2026.11.5`):** accounts `default`, `barandek`, and `bernie`; guild `1484909525340258316`; `#shoptalk` `1546554930553299055`; `#smithy` `1484909526518992919`.
- **Home Assistant facts:** no Home Assistant channel plugin (`skills.entries.openhue.enabled=false`). The lamp is `light.penny_s_lamp` at `http://192.168.1.178:8123`. The breathe effect is the OpenClaw escalation; QNX `ha_local` remains the standalone local-LAN adapter (`claw-nx-pxl.15`).

---

## Unified Deterministic QNX 8.0 → OpenClaw Agent `bernie` Escalation & Recovery (`2026-11-29`)

In the unified hackathon architecture, **QNX 8.0 never calls Home Assistant directly** (`--light-backend` omitted on `clawx_daemon_x86_64`). QNX deterministically evaluates sensors and `CLOCK_MONOTONIC` deadlines, drives the local Claw Buoy, and sends signed `escalate_upstream` / recovery `state_snapshot` frames to OpenClaw `claw-nx-adapter` (`http://192.168.122.1:8787/ingest`), which asynchronously wakes `openclaw/bernie` via `/v1/chat/completions` (`< 10 ms` `/ingest` response within QNX's `500 ms` HTTP bound).

- **QNX Target & Config:** `clawx_daemon_x86_64` on `192.168.122.158`, `--warn1-sustain-ms 0 --ack-window-ms 3000 --recovery-sustain-ms 0`, zero `--light-backend`, `liveDelivery: true`, `clearLampOnRecovery: true`, `agentModel: "openclaw/bernie"`.
- **Trigger caveat:** `28.5°C` indoor + `11.8°C` outdoor observations were signed synthetic test frames (`esp-bernie-e2e-*` / `wx-bernie-e2e-*`) to exercise the full QNX → OpenClaw → Bernie path.

| Stage | Observed Result |
| --- | --- |
| QNX `WARNING_1` (`room_incident`) | `{"state":"warning_1","classification":"room_incident","event_id":1,"revision":1,"eval_max_us":41}` |
| QNX `3 s` `CLOCK_MONOTONIC` deadline -> `escalate_upstream` | `{"state":"warning_1_escalated","classification":"room_incident","event_id":1,"revision":2,"eval_max_us":53}` |
| OpenClaw `/ingest` -> `openclaw/bernie` escalation (`agent:bernie:claw-nx-ev1-rev2`) | `run_id=chatcmpl_639d8e28-cfbe-4b6e-9716-05246011f598`, `http_status=200`, `ok=true`, reply: `Discord message_id: 1576751192690663495 \| Home Assistant HTTP status: 200` (`#shoptalk` `1546554930553299055` + `light.penny_s_lamp` `turn_on` `effect: "breathe"`). |
| QNX recovery (`22.5°C`) -> `normal` (`revision=3`) | `{"state":"normal","classification":"none","event_id":1,"revision":3,"eval_max_us":53}` |
| OpenClaw `state_snapshot` -> `openclaw/bernie` lamp clear (`agent:bernie:claw-nx-clear-ev1-rev3`) | `run_id=chatcmpl_be4e7540-e4f3-4703-a48e-0ebccabbdbbe`, `http_status=200`, `ok=true`, reply: `Home Assistant HTTP status: 200` (`light.penny_s_lamp` `turn_off`). |

---

## Full Physical Hot-Air Dry Run (`2026-12-05` — Zero Synthetic Frames)

End-to-end physical rehearsal with **zero synthetic sensor frames**: warm breath directly on the physical ESP8266EX + DHT22 alongside live Downtown Halifax outdoor weather, live QNX 8.0 `/dev/clawx`, physical Office Buoy touch ACK, and `openclaw/bernie` (`OpenClaw 2026.12.6-beta.1`, `clearLampOnRecovery: false`).

- **Physical Sensors:** ESP8266EX + DHT22 (`192.168.1.81`, `boot_id=esp-51c717-a2e9327d`) rose from `23.8°C` (`38.5% RH`) → **`30.5°C`**; live Downtown Halifax Ambient Weather station reported **`6.3°C`** (`95% RH`, `status="fresh"`).
- **QNX 8.0 Target:** `clawx_daemon_x86_64` on `192.168.122.158` (`boot_id=qnx-demo-1796498324`, `--warn1-sustain-ms 5000 --ack-window-ms 15000 --recovery-sustain-ms 5000`, zero `--light-backend`, `eval_max_us=37–85 µs`).
- **Observed Result (`event_id=3`):**
  - QNX classified `room_incident` (`warning_2`), alerted physical Office Buoy (`192.168.1.190`), and recorded physical touchscreen ACK (`acked: true`, `revision: 2`).
  - QNX sent signed `escalate_upstream` (`ev3 rev1`) to `http://192.168.122.1:8787/ingest`, waking `openclaw/bernie` (`session_key=agent:bernie:claw-nx-ev3-rev1`, `run_id=chatcmpl_55a1ab20-d7ad-4b98-9b92-dc7d0ed7da89`, `http_status=200`, `ok=true`):
    - **Discord `#shoptalk`:** `message_id: 1578855037151477913`
    - **Home Assistant `light.penny_s_lamp`:** `three flash calls and final ON command returned HTTP 200` (left ON after recovery with `clearLampOnRecovery: false`).

---

## December 13 Live Filming Dry Run & 4+ Hour Continuous Soak

Pre-filming end-to-end verification and continuous soak on QNX 8.0 (`192.168.122.158`, `target_caveat=QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT`, `wireless_caveat=LOCAL_WIFI_UDP_IS_BEST_EFFORT_NOT_HARD_REAL_TIME`) with live physical sensors, live Downtown Halifax weather, physical Office Claw Buoy, and live `openclaw/bernie` escalation.

- **Unacknowledged Escalation Dry Run (`2026-12-13T20:20–20:22Z`, no Buoy touch ACK):**
  - Trigger caveat: labeled signed `28.5°C` frames (`boot_id=sim-dryrun-1797193243`) against live Downtown Halifax outdoor reading **`4.9°C`** (`66% RH`, `status="fresh"`).
  - QNX `/dev/clawx` transitioned `normal` -> `warning_1` (`classification="room_incident"`, `event_id=1`, `revision=1`, `eval_max_us=47 µs`), waited out the unacknowledged `15 s` `CLOCK_MONOTONIC` deadline -> `warning_1_escalated` (`revision=2`, `eval_max_us=52 µs`), and dispatched signed `escalate_upstream` to OpenClaw (`/ingest` `status=accepted`).
  - `openclaw/bernie` completed live (`session_key=agent:bernie:claw-nx-ev1-rev2`, `run_id=chatcmpl_6326da52-d9a9-4e58-acaf-bf7f1af3a1f8`, `http_status=200`, `ok=true`):
    - **Discord `#shoptalk`:** `message_id: 1581768161907314741`
    - **Home Assistant `light.penny_s_lamp`:** `HTTP 200 for all commands` (visible flashes not independently verified programmatically)
  - Cool recovery (`23.0°C`) returned QNX to `normal` (`revision=3`, `eval_max_us=63 µs`).
- **Bidirectional Physical Office Buoy Round-Trip (`192.168.1.190:41236` via `:41235` relay):**
  - `QNX->BUOY display_alert` (`ev=1 rev=1`) -> `BUOY->QNX command_receipt` (`stage=applied`, `reason=display_alert`)
  - `QNX->BUOY clear_alert` (`ev=1 rev=2`) -> `BUOY->QNX command_receipt` (`stage=applied`, `reason=clear_alert`)
  - Direct OpenClaw node check (`openclaw nodes invoke ... device.status`) independently returned `ok: true` (`connected: true`).
- **4+ Hour Continuous Live Soak (`2026-12-13T20:48Z` -> `2026-12-14T00:51Z`, `boot_id=qnx-film-1797194917`):**
  - **QNX `/dev/clawx` (`PID 3612702`):** `state="normal"`, `eval_count=3127`, `eval_max_us=112 µs`, `dropped_inbound=0`, `dropped_outbound=0`, `stale_pulse_drops=0`.
  - **Physical ESP8266EX + DHT22 (`room.office.dht11`):** `fresh` (`3.6 s` age), `23.6°C`, `38% RH`, `seq=22384` (`obs_fwd http=200`).
  - **Physical Office Buoy AHT20 (`buoy.office`):** `fresh` (`11 s` age), `25.9°C`, `30.5% RH`, `seq=17200` (`obs_fwd http=200`).
  - **Live Downtown Halifax Weather (`outdoor.halifax.downtown`):** `fresh` (`100.7 s` age), `1.6°C`, `84% RH`, `seq=243` (`obs_fwd http=200`).

