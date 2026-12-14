# claw-nx QNX 8.0 `/dev/clawx` IPC Rule Daemon (`claw-nx-pxl.13`)

Native QNX 8.0 resource manager and real-time rule orchestrator wiring `engine/`, `qnx/ingress/`, `qnx/buoy/`, and `qnx/outbox/` together with explicit thread priority separation, priority-inherited mutexes, and bounded IPC.

## QNX 8.0 Mechanisms Used

- **Resource manager (`ChannelCreate(_NTO_CHF_UNBLOCK | _NTO_CHF_DISCONNECT)` + `dispatch_create_channel` + `resmgr_attach`):** Exposes `/dev/clawx` (`msg_max_size = 2048`) with unprivileged `RESMGR_FLAG_ATTACH_LOCAL` fallback, bounded local JSON observation writes (`_IO_WRITE`), live JSON telemetry status reads (`_IO_READ`), and explicit `_NTO_CHF_UNBLOCK` client cleanup.
- **Priority-inherited monotonic timers (`timer_create(CLOCK_MONOTONIC)` + `SIGEV_PULSE_PRIO_INHERIT`):** Arms, cancels, and re-arms across restart dedicated kernel timers for engine timer slots (`WARN1_SUSTAIN`, `ACK_DEADLINE`, `WARN2_SUSTAIN`, `WARN2_PERSIST`, `RECOVERY_SUSTAIN`, `INDOOR_STALE`, `OUTDOOR_STALE`) with `event_id` carried in `sival_int`.
- **Priority separation & inversion guard (`PTHREAD_PRIO_INHERIT` + `CLOCK_MONOTONIC` condvar):**
  - `rule_dispatch` thread (`prio 14`): runs `dispatch_block` / `dispatch_handler` ONLY — zero socket or disk calls.
  - `net_ingress` thread (`prio 10`): owns `io-sock` UDP sockets (`--sensor-port`, `--buoy-port`), verifies HMAC-SHA256, pushes into bounded `inbox[32]` ring with drop-oldest non-urgent overload policy, and notifies rule thread via `MsgSendPulse`.
  - `local_fanout` thread (`prio 10`): drains its own 32-job queue for nonblocking Buoy UDP sends. The rule channel uses `_NTO_CHF_FIXED_PRIORITY` to avoid inheriting a slower client’s priority.
  - `io_worker` thread (`prio 9`): drains bounded `outq[32]` for signed `protocol/v1` `command_receipt` and `actuator_command` (`escalate_upstream`) enqueuing, atomic `qnx6` checkpoint/outbox `fsync`, and OpenClaw adapter HTTP reconciliation (`--adapter-ip`, `--adapter-port`).
- **Structured logging:** Logs to `slog2` buffer `clawx_daemon` (`rule`) with `event_id` correlation.

## Cross-build (QNX SDP 8.0)

```bash
source /root/qnx800/qnxsdp-env.sh
make -C qnx/daemon x86_64 aarch64le
```

## Running on QNX 8.0

```sh
# Built-in self-test (verifies overload drop policy + CLOCK_MONOTONIC timer pulse)
./clawx_daemon_x86_64 --selftest

# Live coordinator mode (secrets supplied exclusively via environment variables)
CLAWX_INDOOR_SECRET=... CLAWX_OUTDOOR_SECRET=... CLAWX_BUOY_SECRET=... \
CLAWX_QNX_SECRET=... \
./clawx_daemon_x86_64 \
  --state-dir /var/clawx \
  --sensor-port 5510 --buoy-port 5511 \
  --buoy buoy.office.1@192.168.1.190:5520 \
  --adapter-ip 192.168.1.10 --adapter-port 8787
```

*(Note: Verified live on QNX 8.0 x86_64 QEMU (`--selftest`, `pidin` `14r > 10r > 9r`, `0.827 ms` loopback alert+ACK under blocked HTTP in `scripts/qnx-rehearsal.sh`, and `3,127`-eval 4+ hr continuous live soak with `0` drops). All VM measurements carry `target_caveat=QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT`.)*
