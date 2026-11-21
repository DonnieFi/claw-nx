# QNX 8.0 Native IPC / Pulse / `CLOCK_MONOTONIC` Timer Probe (`claw-nx-pxl.2`)

Validates QNX 8.0 target execution using the resource-manager dispatch, pulse, and `CLOCK_MONOTONIC` timer pattern from [docs/qnx-code.md](../../docs/qnx-code.md) (§§2, 10) — no `sleep()` calls — while linking the pure C99 rule engine ([engine/src/clawx_engine.c](../../engine/src/clawx_engine.c)) directly.

## What It Proves
1. **Proof 1 (Monotonic deadline fire + jitter measurement):** Raises `WARNING_1` (`ROOM_INCIDENT`), arms a 50 ms one-shot `CLOCK_MONOTONIC` timer with `SIGEV_PULSE_INT_INIT(..., SIGEV_PULSE_PRIO_INHERIT, deadline_code, event_id=1)`, wakes via `dispatch_block`/`dispatch_handler`, measures actual wakeup delta in µs, and escalates cleanly.
2. **Proof 2 (Ack cancellation & stale pulse drop):** Raises `event_id=2`, sends `PULSE_ACK` via `MsgSendPulse` (cancelling the timer and marking `acked=true`), then injects both a stale `event_id=1` deadline pulse and a racing `event_id=2` deadline pulse, proving both drop (`CLAWX_DROP_STALE_PULSE`) with zero false escalations.
3. **Structured logging:** Registers a dedicated `slog2` buffer (`clawx_probe`) correlating events by `event_id`.

## Build Routes

### Inside the repo QNX SDP 8.0 container (x86_64 QEMU & aarch64le Pi 5)
```bash
tar -cf - engine qnx/probe | docker compose -f qnx/qemu/compose.yaml exec -T qnx bash -lc \
  "rm -rf /tmp/clawx-build && mkdir -p /tmp/clawx-build && tar -xf - -C /tmp/clawx-build && source /root/qnx800/qnxsdp-env.sh >/dev/null && make -C /tmp/clawx-build/qnx/probe x86_64 aarch64le"
```

### Native on a self-hosted QNX 8.0 target
```bash
make -C qnx/probe native
./qnx/probe/build/clawx_ipc_probe
slog2info -b clawx_probe
```

## VM Scheduling Caveat
When executed inside the x86_64 QEMU/KVM guest, wakeup jitter includes Linux host scheduler and hypervisor VM-exit latency. Treat VM traces as functional IPC/timer validation, not bare-metal real-time bounds (measure bare-metal timing on the Raspberry Pi 5 target).
