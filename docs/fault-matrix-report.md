# QNX 8.0 Timing & Continuity Fault-Matrix Report (`claw-nx-pxl.18`)

- **Target:** `QNX qnxqemu 8.0.0 2026/06/05-16:26:03EDT x86pc x86_64` (`192.168.122.158`, 8 vCPUs, 4095 MB RAM, `/dev/hd0t179 on /data type qnx6`)
- **Measurement Harness:** [qnx/harness/run_fault_matrix_qnx.py](../qnx/harness/run_fault_matrix_qnx.py) (executed natively on QNX 8.0 via `/system/bin/python3`)
- **Clock Source:** `CLOCK_MONOTONIC` (`1,000,000 ns` tick resolution on QSTI `x86_64`)
- **Model / LLM Calls on Local Rule Path:** `0` (`zero_llm_calls_on_rule_path = true`)
- **Explicit Caveats:**
  - `target_caveat = QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT` (QNX 8.0 guest runs inside QEMU/KVM under Linux host virtual-CPU scheduling; bare-metal Raspberry Pi 5 numbers must be labeled separately).
  - `wireless_caveat = LOCAL_WIFI_UDP_IS_BEST_EFFORT_NOT_HARD_REAL_TIME` (we never claim hard real-time bounds over 802.11 Wi-Fi or total network independence; local LAN loss transitions explicitly to `unavailable` or `rejected` receipts).
  - **Host UDP forwarding & pending physical gate (`claw-nx-pxl.16`):** Physical ESP8266EX + DHT22 (`192.168.1.78`) resides on the `192.168.1.0/24` Wi-Fi LAN and reaches the QEMU `virbr0` guest (`192.168.122.158:41234`) via host UDP forwarding on `deba` (`192.168.1.176:41234 -> 192.168.122.158:41234`). Stages 2–4 below measure the real QNX `clawx_daemon_x86_64` IPC/UDP/HTTP pipeline against local target sockets; physical ESP32 Claw Buoy (`192.168.1.190`) and physical Home Assistant lamp (`light.penny_lamp`) Wi-Fi stage numbers remain pending `claw-nx-pxl.16` before `claw-nx-pxl.18` closes.

---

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

## 3. Reproducing This Report on QNX 8.0

```bash
scp -o BatchMode=yes qnx/harness/run_fault_matrix_qnx.py \
  qnxuser@192.168.122.158:/data/home/qnxuser/clawx/run_fault_matrix_qnx.py
ssh -o BatchMode=yes qnxuser@192.168.122.158 \
  'python3 -u /data/home/qnxuser/clawx/run_fault_matrix_qnx.py'
```
