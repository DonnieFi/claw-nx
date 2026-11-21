# claw-nx QNX 8.0 `/dev/clawx` IPC Rule Daemon (`claw-nx-pxl.13`)

Native QNX 8.0 resource manager and real-time rule orchestrator wiring `engine/`, `qnx/ingress/`, `qnx/buoy/`, `qnx/light/`, and `qnx/outbox/` together with explicit thread priority separation and bounded IPC.

## QNX 8.0 Mechanisms Used

- **Resource manager (`ChannelCreate(_NTO_CHF_UNBLOCK)` + `dispatch_create_channel` + `resmgr_attach`):** Exposes `/dev/clawx` (`msg_max_size = 2048`) for bounded local JSON observation writes (`_IO_WRITE`), live JSON telemetry status reads (`_IO_READ`), and explicit `_NTO_CHF_UNBLOCK` client cleanup.
- **Priority-inherited monotonic timers (`timer_create(CLOCK_MONOTONIC)` + `SIGEV_PULSE_PRIO_INHERIT`):** Arms and cancels dedicated kernel timers for every engine timer slot (`WARN1_SUSTAIN`, `ACK_DEADLINE`, `WARN2_SUSTAIN`, `WARN2_PERSIST`, `RECOVERY_SUSTAIN`, `INDOOR_STALE`, `OUTDOOR_STALE`) with `event_id` carried in `sival_int`.
- **Priority separation:**
  - `rule_dispatch` thread (`prio 14`): runs `dispatch_block` / `dispatch_handler` ONLY — zero socket or disk calls.
  - `net_ingress` thread (`prio 10`): owns `io-sock` UDP sockets, verifies HMAC-SHA256, pushes into bounded `inbox[32]` ring with drop-oldest non-urgent overload policy, and notifies rule thread via `MsgSendPulse`.
  - `io_worker` thread (`prio 9`): drains bounded `outq[32]` ring for Buoy UDP fanout, bounded local light HTTP, atomic `qnx6` checkpoint/outbox `fsync`, and OpenClaw adapter HTTP reconciliation.
- **Structured logging:** Logs to `slog2` buffer `clawx_daemon` (`rule`) with `event_id` correlation.

## Cross-build (QNX SDP 8.0)

```bash
source /root/qnx800/qnxsdp-env.sh
make -C qnx/daemon x86_64 aarch64le
```

## Target self-test on QNX 8.0

```sh
./clawx_daemon_x86_64 --selftest
```

*(Note: VM measurements carry `target_caveat=QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT`. Bead `claw-nx-pxl.13` stays `in_progress` until `--selftest` executes on the live QNX 8.0 guest and trace/metrics are captured.)*
