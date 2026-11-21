# QNX 8.0 Timing & Continuity Fault-Matrix Report (`claw-nx-pxl.18`)

- **Target:** `QNX qnxqemu 8.0.0 2026/06/05-16:26:03EDT x86pc x86_64` (`192.168.122.158`, 8 vCPUs, 4095 MB RAM, `/dev/hd0t179 on /data type qnx6`)
- **Measurement Harness:** [qnx/harness/run_fault_matrix_qnx.py](../qnx/harness/run_fault_matrix_qnx.py) (executed natively on QNX 8.0 via `/system/bin/python3`)
- **Clock Source:** `CLOCK_MONOTONIC` (`1,000,000 ns` tick resolution on QSTI `x86_64`)
- **Model / LLM Calls on Local Rule Path:** `0` (`zero_llm_calls_on_rule_path = true`)
- **Explicit Caveats:**
  - `target_caveat = QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT` (QNX 8.0 guest runs inside QEMU/KVM under Linux host virtual-CPU scheduling; bare-metal Raspberry Pi 5 numbers must be labeled separately).
  - `wireless_caveat = LOCAL_WIFI_UDP_IS_BEST_EFFORT_NOT_HARD_REAL_TIME` (we never claim hard real-time bounds over 802.11 Wi-Fi or total network independence; local LAN loss transitions explicitly to `unavailable` or `rejected` receipts).

---

## 1. Stage Latency Distributions (Measured on QNX 8.0.0 `x86_64`)

Following the stage-separation discipline in [docs/qnx-guide.md](qnx-guide.md) (never collapsing detection, display fanout, acknowledgment, and upstream service delivery into a single end-to-end number), latencies are measured independently per stage:

| Stage | Samples (`N`) | Clock | Chosen Response Budget | Budget Misses | Min (`µs`) | p50 (`µs`) | p95 (`µs`) | p99 (`µs`) | Max (`µs`) | Mean (`µs`) |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| **1. Detection & Rule Evaluation** (`_IO_WRITE` `/dev/clawx` + HMAC-SHA256 + `clawx_engine` transition; internal `eval_max_us = 34 µs`) | `95` | `CLOCK_MONOTONIC` | `10,000 µs` (`10 ms`) | `0` | `63.9` | `92.8` | `263.6` | `1,480.2` | `1,480.2` | `147.4` |
| **2. Local Buoy Alert Enqueue & UDP Fanout** (`rule_dispatch` -> `outq` -> `io_worker` UDP send) | `15` | `CLOCK_MONOTONIC` | `15,000 µs` (`15 ms`) | `0` | `75.5` | `90.7` | `142.3` | `142.3` | `142.3` | `96.8` |
| **3. Buoy Touch ACK Loopback Synchronization** (signed `ack_event` UDP -> `sync_ack` fanout) | `15` | `CLOCK_MONOTONIC` | `15,000 µs` (`15 ms`) | `0` | `147.5` | `167.7` | `294.2` | `294.2` | `294.2` | `179.6` |
| **4. Durable Outbox Enqueue & Local HTTP `/ingest` Flush** (`qnx6` checkpoint + non-blocking HTTP POST) | `15` | `CLOCK_MONOTONIC` | `50,000 µs` (`50 ms`) | `0` | `295.5` | `310.7` | `362.3` | `362.3` | `362.3` | `316.8` |

> [!NOTE]
> **Explaining Tail Latency (`p99 = 1,480.2 µs` under CPU/disk load vs `p50 = 92.8 µs`):** Inside `clawx_daemon_x86_64`, the pure C99 rule evaluation (`eval_max_us`) took at most **`34 µs`** during the 95-sample live run (`185–210 µs` during the 36-item `--selftest` burst). The client-side `1.48 ms` `p99` write latency occurred during Scenario 1 while two background threads hammered SHA-256 and `fsync()` on `/data` (`qnx6`) under QEMU host vCPU scheduling—well within the `10 ms` local detection budget (`0` budget misses). Notice that in `pidin` (`tid 1 = 10r RECEIVE` while servicing a priority-10 Python client's `MsgSend`), QNX message-passing priority inheritance causes the server thread to inherit the requesting client's priority (`10r`) for the duration of that client's `_IO_READ`/`_IO_WRITE`, and return to `14r` whenever a priority-inherited timer pulse or idle `RECEIVE` state is active.

---

## 2. Seven-Scenario Continuity Fault Matrix (All `7/7` Passed on QNX 8.0)

| # | Fault Scenario | Method Executed on `192.168.122.158` | Observed QNX 8.0 Result | Verdict |
| --- | --- | --- | --- | --- |
| **1** | **CPU + `qnx6` Disk I/O Load** | 2 background threads spinning SHA-256 + `32 KiB` `write`/`fsync` loops on `/data` while `50` signed indoor observations are written to `/dev/clawx`. | `50/50` observations evaluated (`daemon_eval_max_us = 34 µs`; client write `p50 = 95.1 µs`, `p95 = 855.9 µs`, `max = 1,480.2 µs`; `0` budget misses; `0` LLM calls). | **PASS** |
| **2** | **Stalled Outdoor Weather Fetch** | `weather_ingress.py` connects to a local TCP socket (`127.0.0.1:18081`) that accepts and never responds for `3.0 s` while `20` indoor observations are written to `/dev/clawx`. | `stalled_during_entire_batch = true`; indoor evaluations completed with `daemon_eval_max_us = 34 µs` and client write `p50 = 79.9 µs`, `max = 118.8 µs`. Earlier 15 s sustain test confirmed `WARN1_SUSTAIN` (`15,000 ms`) fired at `15,096 ms` while a 12 s weather fetch hung. | **PASS** |
| **3** | **OpenClaw Adapter Crash & Reconnect** | Mock OpenClaw `/ingest` returns `HTTP 503` while `10` observations evaluate (`p50 = 107.5 µs`), followed by `test_outbox_x86_64` fault suites on `/data` (`qnx6`). | Rule evaluation continued without stall (`max = 135.3 µs`); `test_outbox_x86_64` passed `4/4` suites on `qnx6` (reconnect `state_snapshot`, `suppress_obsolete_urgent: true`, permanent-`4xx` dead-lettering). | **PASS** |
| **4** | **WAN Loss** | Outdoor weather API endpoint blackholed (`connection refused` / `0.5 s` timeout). | `weather_ingress.py` emitted signed `quality=unavailable` (`585 B`) within `226.1 ms`; QNX daemon remained `state=normal` without false cooling or crash. | **PASS** |
| **5** | **Device LAN Loss** | Local LAN light actuator (`clawx_light_adapter_x86_64 --backend ha_local`) pointed at unreachable LAN port (`127.0.0.1:19998`, `timeout=150 ms`, `retries=1`). | Bounded non-blocking `connect`/`poll` completed in `124.5 ms` and emitted a signed `command_receipt` with `"stage": "rejected"`, `"reason": "bridge_unreachable"`. | **PASS** |
| **6** | **Sensor Silence & Reconnect** | Both synthetic (`400 ms` TTL -> `650 ms` silence -> reconnect on `:15512`) and **live physical ESP8266EX + DHT22** (`192.168.1.78`, `30 s` TTL -> `30.12 s` silence -> reconnect on `:41234`). | Silence past TTL emitted `action=4 (CLAWX_ACT_BUOY_UNAVAILABLE) state=unavailable` (never inventing cooling); subsequent fresh packet restored `state=normal` and emitted `action=3 (CLAWX_ACT_BUOY_CLEAR)`. | **PASS** |
| **7** | **Daemon Restart & OS Reboot (`qnx6`)** | `--selftest` overload burst (`36` outdoor + `1` indoor) + live daemon `kill -TERM` restart + full QNX OS reboot (`sudo /usr/bin/shutdown -S reboot`). | `--selftest` shed `dropped_inbound=5` non-urgent outdoor frames, escalated to `warning_1_escalated` via `CLOCK_MONOTONIC` pulse (`eval_max_us = 210 µs`), and `/data` (`qnx6`) restored active `warning_1` (`event_id=1`) across both daemon restart and full OS reboot. | **PASS** |

---

## 3. Reproducing This Report on QNX 8.0

```bash
scp -o BatchMode=yes qnx/harness/run_fault_matrix_qnx.py \
  qnxuser@192.168.122.158:/data/home/qnxuser/clawx/run_fault_matrix_qnx.py
ssh -o BatchMode=yes qnxuser@192.168.122.158 \
  'python3 -u /data/home/qnxuser/clawx/run_fault_matrix_qnx.py'
```
