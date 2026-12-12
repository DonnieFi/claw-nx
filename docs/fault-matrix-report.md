# QNX 8.0 Timing & Continuity Fault-Matrix Report (`claw-nx-pxl.18`)

For the latest QEMU runs and separate operator touch test, see [readiness review](readiness-review.md). The historical serial exercise cannot establish a gateway or WAN outage.

- **Target:** `QNX qnxqemu 8.0.0 2026/06/05-16:26:03EDT x86pc x86_64` (`192.168.122.158`, 8 vCPUs, 4095 MB RAM, `/dev/hd0t179 on /data type qnx6`)
- **Measurement Harness:** [qnx/harness/run_fault_matrix_qnx.py](../qnx/harness/run_fault_matrix_qnx.py) (executed natively on QNX 8.0 via `/system/bin/python3`)
- **Clock Source:** `CLOCK_MONOTONIC` (`1,000,000 ns` tick resolution on QSTI `x86_64`)
- **Model / LLM Calls on Local Rule Path:** `0` (`zero_llm_calls_on_rule_path = true`)
- **Explicit Caveats:**
  - `target_caveat = QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT` (QNX 8.0 guest runs inside QEMU/KVM under Linux host virtual-CPU scheduling; bare-metal Raspberry Pi 5 numbers must be labeled separately).
  - `wireless_caveat = LOCAL_WIFI_UDP_IS_BEST_EFFORT_NOT_HARD_REAL_TIME` (we never claim hard real-time bounds over 802.11 Wi-Fi or total network independence; local LAN loss transitions explicitly to `unavailable` or `rejected` receipts).
  - **Host UDP forwarding & physical gate (`claw-nx-pxl.16`):** Physical ESP8266EX + DHT22 (`192.168.1.78`) and physical ESP32 Office Buoy (`192.168.1.190`) reside on the `192.168.1.0/24` Wi-Fi LAN and communicate with the QEMU `virbr0` guest (`192.168.122.158`) via host UDP forwarding on `deba` (`:41234` indoor sensor, `:41235` Buoy). Section 1 below reports QNX loopback IPC/UDP/HTTP stage distributions; Section 2a reports the physical Wi-Fi Office Buoy and LAN `ha_local` Penny's lamp (`light.penny_s_lamp` on `192.168.1.178:8123`) stage numbers recorded after closing `claw-nx-pxl.5`, `claw-nx-pxl.15`, and `claw-nx-pxl.16`.

---

## December 11 readiness rehearsal — isolate the local response

The original matrix tested a quick HTTP 503. That **missed a slow, still-connected gateway**. In the new scenario 3, a mock server holds a telemetry POST open for up to 250 ms. Only after the server signals that it is waiting does the harness inject heat, wait for a matching display command, send a signed ACK and look for both `sync_ack` and QNX's ACK bit. The harness releases HTTP afterward. Each UDP wait is capped at 100 ms.

| QNX 8.0 x86_64 QEMU · synthetic inputs and loopback | Local probe while HTTP waits | ACK → sync_ack max (15 regular cycles) | Over 15 ms |
| --- | --- | ---: | ---: |
| Shared worker, fixed dispatch priority | No alert in 100 ms | 20.204 ms | 9/15 |
| Separate LAN output, first run | Alert + ACK in 0.865 ms | 0.2504 ms | 0/15 |
| Separate LAN output, repeat | Alert + ACK in 0.827 ms | 0.2222 ms | 0/15 |

The [repeat evidence](rehearsal-2026-12-11.json) shows 7/7 functional scenarios. The four stage maxima were 3.4445 ms (125 client writes), 0.5883 ms (15 display sends), 0.2222 ms (15 ACK fanouts) and 29.8455 ms (15 upstream deliveries). No measured misses in this run. Not worst-case bounds or a new physical test. [Reproduce below](#3-reproducing-this-report-on-qnx-80).

### Unattended readiness check, December 11

A [further matrix run](rehearsal-2026-12-11-final.json) passed all seven scenarios on the x86_64 QEMU guest. The held-HTTP alert and ACK probe took 0.949 ms. The shared-worker comparison already used fixed dispatch priority, so it isolates the effect of separating LAN delivery. Fixed priority independently keeps the dispatcher at 14r after client IPC.

In a separate run with default 15-second timers, the adapter port was closed when a synthetic 28.5 °C reading triggered event 1. A simulated Buoy received `display_alert`, returned a signed ACK and received `sync_ack`. The daemon still showed event 1 revision 2 acknowledged after its deadline. The returning HTTP receiver captured the acknowledged snapshot. A 21.5 °C reading led to normal at revision 3. The next heat cycle reached event 2 revision 2, `warning_1_escalated`. The bridge accepted the captured signed frames in an isolated SQLite store.

A second run linked the guest to a dedicated OpenClaw gateway via loopback SSH forwarding. The installed adapter served all six pages before shutdown. With that gateway stopped, QNX sent the display command and synchronized a simulated tap. After the original deadline, restarting the gateway returned event 1 revision 2 with `acked=true` and no remaining timer through `clawx_room_state`. After cooling and reheating, `clawx_event_history` still showed the original acknowledgment and 4.5 °C outdoor sample. Only event 2 escalated, with exactly one mock delivery. This test used synthetic inputs and disabled live side effects.

The production gateway stayed up throughout. A separate test replayed the signed QNX escalation through the readiness coordinator with a test label and a dedicated agent session. OpenClaw reported one Discord message ID. It reported HTTP 502 on the first Home Assistant pulse and on the read-only follow-up. The gateway's HTTP 200 establishes agent completion only. Lamp state and three flashes remain unverified. No additional notification or pulse retry was requested after the uncertain result.

The outdoor station separately returned 1.2 °C and 95% humidity at 22:44 UTC. The outage scenario used a synthetic 4.5 °C outdoor sample. On the lab LAN, a separate 65-second passive check observed five Office Buoy packets (sequences 5224–5228) and no DHT22 packets. A second listen verified Buoy sequences 5253 and 5254 against the configured keyring. This run does not establish physical sensor-to-screen delivery or touch ACK on this build.

**Historical baseline follows.** The original measurements below predate the separate LAN sender and the HTTP hold probe.

## 1. Stage Latency Distributions (Measured on QNX 8.0.0 `x86_64`)

Following the stage-separation discipline in [docs/qnx-guide.md](qnx-guide.md) (never collapsing detection, display fanout, acknowledgment, and upstream service delivery into a single end-to-end number), latencies are measured independently per stage across real daemon transitions:

| Stage | Samples (`N`) | Clock | Chosen Response Budget | Budget Misses | Min (`µs`) | p50 (`µs`) | p95 (`µs`) | p99 (`µs`) | Max (`µs`) | Mean (`µs`) |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| **1. Detection & Rule Evaluation** (`_IO_WRITE` `/dev/clawx` + HMAC-SHA256 + `clawx_engine` transition; internal `daemon_eval_max_us = 20 µs`) | `125` | `CLOCK_MONOTONIC` | `10,000 µs` (`10 ms`) | `0` | `72.8` | `105.9` | `294.7` | `790.1` | `903.3` | `145.7` |
| **2. Local Buoy Alert Enqueue & UDP Fanout** (`28.5°C` `/dev/clawx` write -> `rule_dispatch` -> `outq` -> `io_worker` (`prio 9r`) `qnx6` sync + signed `display_alert` UDP received on `:15520`) | `15` | `CLOCK_MONOTONIC` | `15,000 µs` (`15 ms`) | `0` | `512.5` | `8,236.1` | `14,473.8` | `14,473.8` | `14,473.8` | `8,346.4` |
| **3. Buoy Touch ACK -> Daemon `sync_ack` Fanout** (signed `ack_event` UDP sent to `--buoy-port 15511` -> `net_ingress` (`10r`) -> `MsgSendPulse` -> `rule_dispatch` (`14r`) -> `io_worker` (`9r`) signed `sync_ack` UDP received on `:15520`) | `15` | `CLOCK_MONOTONIC` | `15,000 µs` (`15 ms`) | `5` | `9,180.3` | `13,878.6` | `28,702.0` | `28,702.0` | `28,702.0` | `15,420.9` |
| **4. `WARNING_2` Outbox `qnx6` Sync & HTTP `/ingest` Delivery** (`31.0°C` `/dev/clawx` write -> `io_worker` (`9r`) local light HTTP + `qnx6` `fsync` + signed `escalate_upstream` HTTP POST received by `/ingest`) | `15` | `CLOCK_MONOTONIC` | `50,000 µs` (`50 ms`) | `0` | `16,201.9` | `18,282.3` | `35,632.5` | `35,632.5` | `35,632.5` | `20,878.1` |

> [!NOTE]
> **Explaining Stage 3 Budget Misses (`5/15` above `15 ms`, `p50 = 13.88 ms`, `max = 28.70 ms`) & Priority Separation:**
> - **Stage 1 (`daemon_eval_max_us = 20 µs`, client write `p50 = 105.9 µs`, `0` misses):** The high-priority `rule_dispatch` thread (`prio 14r`) evaluates rules and arms `CLOCK_MONOTONIC` kernel timers in tens of microseconds because it never touches network or disk I/O.
> - **Why Stage 3 had 5 samples between `15 ms` and `28.7 ms`:** In our 15-cycle stress loop, each Buoy `ack_event` arrives immediately after `WARNING_1` enqueues a disk sync (`need_disk_sync = true`) onto the **lowest-priority `io_worker` thread (`prio 9r`)**. While `net_ingress` (`prio 10r`) and `rule_dispatch` (`prio 14r`) process the `ack_event` and cancel the `CLOCK_MONOTONIC` `ACK_DEADLINE` kernel timer in under `200 µs` (preventing false escalation!), the outbound `sync_ack` UDP packet is dispatched by `io_worker` (`prio 9r`), which completes its in-flight `qnx6` `atomic_write_file` (`fsync(fd)` + `rename` + `fsync(dir_fd)`) from the preceding `WARNING_1` transition before draining the next `outq` batch (`~8–14 ms` per `qnx6` `fsync` pair under QEMU virtual-disk emulation). This directly demonstrates why QNX timer cancellation lives on `rule_dispatch` (`prio 14r`) while disk and socket flushes live on `io_worker` (`prio 9r`).

---

## 2. Seven-Scenario Continuity Fault Matrix (All `7/7` Passed on QNX 8.0)

| # | Fault Scenario | Method Executed on `192.168.122.158` | Observed QNX 8.0 Result | Verdict |
| --- | --- | --- | --- | --- |
| **1** | **CPU + `qnx6` Disk I/O Load** | 2 background threads spinning SHA-256 + `32 KiB` `write`/`fsync` loops on distinct `/data` files (`io_churn_0.bin`, `io_churn_1.bin`) while `50` signed indoor observations are written to `/dev/clawx`. | `50/50` observations evaluated (`daemon_eval_max_us = 20 µs`; client write `p50 = 93.8 µs`, `p95 = 777.9 µs`, `max = 903.3 µs`; `0` budget misses; `0` LLM calls). | **PASS** |
| **2** | **Stalled Outdoor Weather Fetch** | `weather_ingress.py` connects to a local TCP socket (`127.0.0.1:18081`) that accepts and never responds for `3.0 s` while `20` indoor observations are written to `/dev/clawx`. | `stalled_during_entire_batch = true`; indoor evaluations completed with `daemon_eval_max_us = 20 µs` and client write `p50 = 80.2 µs`, `max = 121.9 µs`. Earlier 15 s sustain test confirmed `WARN1_SUSTAIN` (`15,000 ms`) fired at `15,096 ms` while a 12 s weather fetch hung. | **PASS** |
| **3** | **OpenClaw Adapter Crash & Live Reconnect** | Mock OpenClaw `/ingest` returns `HTTP 503` while a `31.2°C` `WARNING_2` + `9` follow-up observations are written to `/dev/clawx`; once `io_worker` observes live `HTTP 503`, adapter returns online as room recovers (`24.0°C`), followed by `test_outbox_x86_64` fault suites on `/data` (`qnx6`). | `live_503_observed = true`, `live_reconnect_snapshot_received = true` (`kind = "state_snapshot"`, `suppress_obsolete_urgent = true`); rule writes during outage averaged `106.5 µs` (`max = 146.6 µs`); `test_outbox_x86_64` passed `4/4` suites on `qnx6`. | **PASS** |
| **4** | **WAN Loss** | Outdoor weather API endpoint blackholed (`connection refused` / `0.5 s` timeout). | `weather_ingress.py` emitted signed `quality=unavailable` (`585 B`) within `228.9 ms`; QNX daemon ingested the packet (`eval_count_delta = 1`) and remained `state=normal` without false cooling or crash. | **PASS** |
| **5** | **Device LAN Loss** | Local LAN light actuator (`clawx_light_adapter_x86_64 --backend ha_local`) pointed at unreachable LAN port (`127.0.0.1:19998`, `timeout=150 ms`, `retries=1`). | Bounded non-blocking `connect`/`poll` completed in `134.1 ms` and emitted a signed `command_receipt` with `"stage": "rejected"`, `"reason": "bridge_unreachable"`. | **PASS** |
| **6** | **Sensor Silence & Reconnect** | Both synthetic (`400 ms` TTL -> `650 ms` silence -> reconnect on `:15512`) and **live physical ESP8266EX + DHT22** (`192.168.1.78` forwarded via `deba:41234 -> 192.168.122.158:41234`, `30 s` TTL -> `30.12 s` silence -> reconnect). | Silence past TTL emitted `action=4 (CLAWX_ACT_BUOY_UNAVAILABLE) state=unavailable` (never inventing cooling); subsequent fresh packet restored `state=normal` and emitted `action=3 (CLAWX_ACT_BUOY_CLEAR)`. | **PASS** |
| **7** | **Live Daemon `qnx6` Restart & Overload Self-Test** | Triggered active `WARNING_1` (`28.6°C`, `event_id=17`) on live daemon, synced `state.bin` to `/data` (`qnx6`), killed and restarted `clawx_daemon_x86_64`, verified `/dev/clawx` restored `state=warning_1, event_id=17`, and ran `--selftest` (`36` outdoor + `1` indoor). | Live daemon restart restored `{"state":"warning_1","event_id":17,"revision":1}` from `qnx6`; `--selftest` shed `dropped_inbound=5` non-urgent outdoor frames and escalated to `warning_1_escalated` via `CLOCK_MONOTONIC` pulse (`eval_max_us = 142 µs`). | **PASS** |

---

## 2a. Physical Hardware Stage Latencies (`claw-nx-pxl.16`, OpenClaw Stopped, No WAN)

Historical serial measurements used an earlier version of [qnx/harness/verify_physical_slice.py](../qnx/harness/verify_physical_slice.py) against the live QNX 8.0.0 `x86_64` daemon (`192.168.122.158`, `pidin` thread priorities `14r > 10r > 9r`), physical ESP32 Office Buoy (`192.168.1.190`, `MAC d8:13:2a:2e:84:28`, ESP-IDF v5.4.2, OpenClaw Gateway disconnected), and physical Penny's lamp (Philips Hue bulb via LAN Home Assistant `ha_local` on `192.168.1.178:8123`, entity `light.penny_s_lamp`):

- **Caveats:** `target_caveat=QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT`, `wireless_caveat=LOCAL_WIFI_UDP_IS_BEST_EFFORT_NOT_HARD_REAL_TIME`.

| Physical Stage (`OpenClaw stopped`, `no WAN`) | Samples (`N`) | Min (`ms`) | p50 (`ms`) | p95 (`ms`) | Max (`ms`) | Mean (`ms`) |
| --- | --- | --- | --- | --- | --- | --- |
| **QNX 8.0 -> Physical Office Buoy `display_alert` + signed `applied` receipt RTT** (`192.168.122.158` -> `deba:41235` -> Wi-Fi `192.168.1.190:41236` -> signed `command_receipt`) | `5` | `11.05` | `19.52` | `50.86` | `50.86` | `23.94` |
| **Physical Office Buoy `ack_event` -> QNX 8.0 `sync_ack` + signed `applied` receipt RTT** (`192.168.1.190` -> QNX `net_ingress` `10r` -> `rule_dispatch` `14r` -> `io_worker` `9r` `sync_ack` -> Buoy receipt) | `5` | `30.00` | `41.41` | `50.37` | `50.37` | `41.11` |
| **QNX 8.0 -> `ha_local` Penny's Lamp HTTP Actuation + signed `applied` receipt** (`clawx_light_adapter_x86_64` over SSH -> `192.168.1.178:8123` `POST /api/services/light/turn_on` `light.penny_s_lamp`, HTTP 200) | `5` | `130.22` | `133.26` | `142.17` | `142.17` | `134.77` |

- **Physical ESP8266EX + DHT22 (`192.168.1.78`, `MAC 24:4c:ab:51:c7:17`, `/dev/ttyUSB1`) live ambient ingestion:** Live UDP frame (`seq=15`, `quality="ok"`, `temp_c=23.5°C`, `humidity_pct=45.3% RH`) ingested directly into QNX `/dev/clawx` (`state=normal`, `eval_count=1`, `eval_max_us=258 µs`); the 5 alert/ACK cycles used signed threshold-crossing observations (`28.5°C`) carrying the same `esp8266.office.1` peer identity, and physical XPT2046 touchscreen ACK (`pixel=291,133`) was verified on `192.168.1.190` in `claw-nx-pxl.5` (`event_id=106`, `rtt_ms=4038` including human touch reaction time).
- **Injected unavailable-sensor continuity check (`verify_physical_slice.py`):** Indoor `quality=unavailable` packet transitioned QNX `/dev/clawx` to `state=unavailable` and fanned out `display_unavailable` to the physical Office Buoy; fresh recovery observation restored `state=normal` without inventing cooling.

---

## 3. Reproducing This Report on QNX 8.0

Use a dedicated idle QNX Quickstart VM with Python 3, key-based SSH and the lab's noninteractive sudo already configured. The host needs Bash, Docker Compose, the running SDP container and its existing license. See [codelab setup](codelab-qnx-slow-fetch-vs-rule.md). Substitute your guest address. No live hardware or service credentials are needed.

```bash
scripts/qnx-rehearsal.sh qnxuser@192.168.122.158 > report.json
python3 -c 'import json; d=json.load(open("report.json")); print(d["all_passed"], d["all_within_budgets"], d["scenarios"][2], d["post_load_threads"])'
```

The script prints fresh SDP and guest directories on stderr. It refuses an existing `/dev/clawx`. A functional failure returns nonzero; inspect timing budgets separately. Synthetic sustain delays are zero and the ACK window is 5 s. Do not run against an occupied or production guest.
