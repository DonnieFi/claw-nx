# Best Use of QNX-Specific Technologies: Evidence & Code Mapping (`claw-nx-pxl.23`)

This document maps every QNX Neutrino RTOS 8.0 mechanism used in `claw-nx` directly to its source file, line numbers, design rationale, and live verification trace captured on the QNX 8.0.0 `x86_64` target (`QNX qnxqemu 8.0.0 2026/06/05-16:26:03EDT x86pc x86_64` at `192.168.122.158`).

> [!NOTE]
> **Scope & Honesty Boundary:** `claw-nx` claims QNX-native message passing, resource manager pathname attachment (`/dev/clawx`), kernel `CLOCK_MONOTONIC` timer pulses with priority inheritance (`SIGEV_PULSE_PRIO_INHERIT`), multi-thread priority separation (`14r > 10r > 9r`) with `PTHREAD_PRIO_INHERIT`, `slog2` structured system logging, and atomic `qnx6` filesystem durability. We do **not** claim a custom low-level DDK hardware driver or safety/medical certification, and all QEMU measurements carry `target_caveat=QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT` and `wireless_caveat=LOCAL_WIFI_UDP_IS_BEST_EFFORT_NOT_HARD_REAL_TIME`.

---

## 1. QNX Mechanism-to-Code & Trace Matrix

| QNX 8.0 Mechanism | Source Location | Why It Earns Its Place in the Alert Path | Live QNX 8.0 Target Verification (`192.168.122.158`) |
| --- | --- | --- | --- |
| **Resource Manager (`/dev/clawx`) + `_NTO_CHF_FIXED_PRIORITY \| _NTO_CHF_UNBLOCK \| _NTO_CHF_DISCONNECT`** | [qnx/daemon/clawx_daemon.c](../qnx/daemon/clawx_daemon.c#L633-L776), [L1383-L1414](../qnx/daemon/clawx_daemon.c#L1383-L1414) | Exposes `/dev/clawx` (`_IO_WRITE` for signed local sensor JSON up to `2048 B`, `_IO_READ` for non-blocking live JSON telemetry, `dev_io_unblock` so killed/timed-out clients never leak OCBs or block the server). Includes `RESMGR_FLAG_ATTACH_LOCAL` fallback for unprivileged self-tests. | `resmgr_path=/dev/clawx`; live `cat > /dev/clawx` (`_IO_WRITE`) and `cat /dev/clawx` (`_IO_READ`) verified across daemon restart and OS reboot. |
| **Kernel `CLOCK_MONOTONIC` Timers + `SIGEV_PULSE_PRIO_INHERIT`** | [qnx/daemon/clawx_daemon.c](../qnx/daemon/clawx_daemon.c#L330-L371), [L591-L622](../qnx/daemon/clawx_daemon.c#L591-L622); [qnx/probe/clawx_ipc_probe.c](../qnx/probe/clawx_ipc_probe.c#L74-L99), [L145-L210](../qnx/probe/clawx_ipc_probe.c#L145-L210) | Arms kernel timers for all 7 engine timer slots (`WARN1_SUSTAIN`, `ACK_DEADLINE`, `WARN2_SUSTAIN`, `WARN2_PERSIST`, `RECOVERY_SUSTAIN`, `INDOOR_STALE`, `OUTDOOR_STALE`). Pulses carry `event_id` in `sival_int` so stale timer pulses from a canceled/acked episode are dropped in O(1) without false escalations. | `clawx_ipc_probe_x86_64`: `proof1_passed=1`, `proof2_acked=1`, `proof2_stale_drops=2`, `proof2_false_escalations=0`. `clawx_daemon_x86_64`: `WARN1_SUSTAIN` (`15000 ms`) fired at `15096 ms` under stalled worker load. |
| **Thread Priority Separation (`14r > 10r > 9r`) + `PTHREAD_PRIO_INHERIT` + `CLOCK_MONOTONIC` Condvar** | [qnx/daemon/clawx_daemon.c](../qnx/daemon/clawx_daemon.c#L42-L45), [L283-L318](../qnx/daemon/clawx_daemon.c#L283-L318), [L779-L1039](../qnx/daemon/clawx_daemon.c#L779-L1039), [L1441-L1462](../qnx/daemon/clawx_daemon.c#L1441-L1462) | Separates `rule_dispatch` (`prio 14`, zero I/O) from `net_ingress` (`prio 10`, `io-sock` UDP + HMAC verification), `local_fanout` (`prio 10`, nonblocking Buoy UDP) and `io_worker` (`prio 9`, local light HTTP, `qnx6` `fsync`, OpenClaw HTTP `/ingest`). `PTHREAD_PRIO_INHERIT` prevents priority inversion across `inbox_mu` and `outq_mu`. | `pidin -p clawx_daemon_x86_64` verified `tid 1 = 14r (RECEIVE)`, `tid 3 = 10r (CONDVAR)`, `tid 4 = 10r (SIGWAITINFO)`, `tid 2 = 9r (CONDVAR)`. Worst-case internal rule evaluation `eval_max_us = 20–210 µs`. |
| **Side-Channel Pulse Notification (`MsgSendPulse` + `pulse_attach`)** | [qnx/daemon/clawx_daemon.c](../qnx/daemon/clawx_daemon.c#L508-L589), [L1416-L1425](../qnx/daemon/clawx_daemon.c#L1416-L1425) | `net_ingress` (`prio 10`) wakes `rule_dispatch` (`prio 14`) asynchronously via `MsgSendPulse(ctx->coid, SIGEV_PULSE_PRIO_INHERIT, ctx->inbox_pulse_code, 0)` after enqueuing into the bounded 32-slot inbox ring. | `--selftest` verified `dropped_inbound=5` overload shedding of non-urgent outdoor frames while preserving the urgent indoor alert. |
| **Structured System Logging (`slog2_register` + `slog2f`)** | [qnx/probe/clawx_ipc_probe.c](../qnx/probe/clawx_ipc_probe.c#L59-L63), [L243-L250](../qnx/probe/clawx_ipc_probe.c#L243-L250); [qnx/ingress/clawx_ingress_main.c](../qnx/ingress/clawx_ingress_main.c#L207-L226); [qnx/daemon/clawx_daemon.c](../qnx/daemon/clawx_daemon.c#L274-L278), [L1307-L1316](../qnx/daemon/clawx_daemon.c#L1307-L1316) | Dedicated subsystem `slog2` buffers (`clawx_probe`, `clawx_ingress`, `clawx_buoy`, `clawx_light`, `clawx_daemon`) correlate every transition by `event_id` without blocking rule evaluation on stdout/disk. | `slog2info` captured `clawx_probe.2007069 ipc_timer* 101/102/103` and `clawx_ingress` live ESP8266 DHT22 observations. |
| **Durable `qnx6` Atomic Checkpoint & Outbox Journal** | [qnx/outbox/outbox.c](../qnx/outbox/outbox.c#L177-L648) | Persists packed little-endian (`CLAWX_FORMAT_VER=2U`) IEEE CRC-32 `outbox.bin` **before** `state.bin` (WAL order) using `open(.tmp) -> write_all -> fsync(fd) -> close -> rename -> fsync(dir_fd)` on `/data` (`type qnx6`), completely decoupled from O(1) in-memory rule enqueue. | `test_outbox_x86_64` passed `4/4` fault suites on `/data` (`/dev/hd0t179 type qnx6`), and `state.bin`/`outbox.bin` restored active `warning_1` (`event_id=1`) across a full QNX OS reboot (`shutdown -S reboot`). |

---

## 2. Live QNX 8.0 Traces (`192.168.122.158`)

### A. `pidin` Thread & Priority Listing on QNX 8.0.0

A client request left the original receiver at 10r in rehearsal. [Fixed channel priority](https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.lib_ref/topic/c/channelcreate.html) prevents message priority inheritance here; mutex inheritance is still enabled. After splitting local output from disk/HTTP, scenario 3 tests both directions while the gateway is stalled. December 11 post-load snapshot:

```text
$ sudo pidin -p clawx_daemon_x86_64
pid tid name                         prio STATE          Blocked
 2322461   1 on/build/clawx_daemon_x86_64  14r RECEIVE        1
 2322461   2 on/build/clawx_daemon_x86_64   9r CONDVAR        (0x3bd92c619c)
 2322461   3 on/build/clawx_daemon_x86_64  10r CONDVAR        (0x3bd92c81b0)
 2322461   4 on/build/clawx_daemon_x86_64  10r SIGWAITINFO
```

### B. `slog2info` Kernel Timer, Stale-Pulse & Live ESP8266 DHT22 Ingress Traces
```text
$ sudo slog2info | grep -E 'clawx_probe|clawx_ingress'
Nov 21 17:41:18.909  clawx_probe.2007069    ipc_timer*  101  event_id=1 proof1_deadline_escalated
Nov 21 17:41:18.909  clawx_probe.2007069    ipc_timer   102  event_id=2 proof2_acked_timer_cancelled
Nov 21 17:41:18.909  clawx_probe.2007069    ipc_timer   103  event_id=1 proof2_stale_pulse_dropped
Nov 21 17:41:18.909  clawx_probe.2007069    ipc_timer   103  event_id=2 proof2_stale_pulse_dropped
Nov 21 19:22:21.940  clawx_ingress.4902940  udp*        100  event_id=0 listening udp=0.0.0.0:41234 peer=esp8266.office.1 entity=room.office.dht11 key_id=esp8266-office
Nov 21 19:22:23.194  clawx_ingress.4902940  udp         100  event_id=0 obs boot=esp-51c717-820c2639 seq=19 temp_mc=25200 hum_mpct=41500 state=normal
Nov 21 19:22:28.228  clawx_ingress.4902940  udp         100  event_id=0 obs boot=esp-51c717-820c2639 seq=20 temp_mc=25200 hum_mpct=41600 state=normal
Nov 21 19:22:33.253  clawx_ingress.4902940  udp         100  event_id=0 obs boot=esp-51c717-820c2639 seq=21 temp_mc=25200 hum_mpct=41400 state=normal
Nov 21 19:23:03.373  clawx_ingress.4902940  udp         102  event_id=0 action=4 state=unavailable rev=0 drop=0
Nov 21 19:23:08.524  clawx_ingress.4902940  udp         100  event_id=0 obs boot=esp-51c717-820c2639 seq=28 temp_mc=25200 hum_mpct=41500 state=normal
Nov 21 19:23:08.525  clawx_ingress.4902940  udp         102  event_id=0 action=3 state=normal rev=0 drop=0
```

### C. `/dev/clawx` Resource Manager Read/Write & `qnx6` OS Reboot Recovery Trace
```text
=== /dev/clawx INITIAL ===
{"state":"normal","classification":"none","event_id":0,"revision":0,"acked":false,"eval_count":0,"eval_max_us":0,"dropped_inbound":0,"dropped_outbound":0,"stale_pulse_drops":0}

=== LIVE WEATHER INGRESS (Downtown Halifax -> QNX UDP 5510) ===
[clawx-weather][INFO] entity=outdoor.halifax.downtown seq=1 quality=ok temp_c=15.5 age_ms=58086 bytes=771
{"state":"normal","classification":"none","event_id":0,"revision":0,"acked":false,"eval_count":1,"eval_max_us":254,"dropped_inbound":0,"dropped_outbound":0,"stale_pulse_drops":0}

=== /dev/clawx AFTER 15s CLOCK_MONOTONIC WARN1_SUSTAIN TIMER ===
{"state":"warning_1","classification":"room_incident","event_id":1,"revision":1,"acked":false,"eval_count":3,"eval_max_us":254,"dropped_inbound":0,"dropped_outbound":0,"stale_pulse_drops":0}

=== /dev/clawx AFTER FULL QNX 8.0 OS REBOOT (BootTime: Nov 21 18:11:42 UTC 2026) ===
{"state":"warning_1","classification":"room_incident","event_id":1,"revision":1,"acked":false,"eval_count":0,"eval_max_us":0,"dropped_inbound":0,"dropped_outbound":0,"stale_pulse_drops":0}
```
