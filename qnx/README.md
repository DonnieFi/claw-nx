# QNX 8.0 RTOS Runtime & Subsystems (`qnx/`)

Native QNX Neutrino RTOS 8.0 C99 services, low-priority Python outdoor weather ingress, timing/continuity fault-matrix harnesses, and the containerized QNX SDP 8.0 QEMU bring-up environment.

Every C99 target cross-compiles cleanly with `qcc 12.2.0` (`-Wall -Wextra -Werror`) for both **`x86_64`** (QEMU Quickstart VM) and **`aarch64le`** (Raspberry Pi 5) — `12/12` builds verified.

## Subsystems

| Directory | Role | Verification |
| --- | --- | --- |
| [`daemon/`](daemon/) | Unified `/dev/clawx` resource manager & real-time rule orchestrator (`14r > 10r > 9r`, `_NTO_CHF_FIXED_PRIORITY`, `PTHREAD_PRIO_INHERIT`, `CLOCK_MONOTONIC` timer pulses, `slog2`) | Verified live on QNX 8.0 (`0.827 ms` QEMU loopback alert+ACK under blocked HTTP; `3,127`-eval 4+ hr soak, `0` drops) |
| [`ingress/`](ingress/) | `io-sock` UDP sensor ingress (`hmac_sha256`, bounded depth-aware JSON parser, monotonic age translation, `slog2`) | `7/7` host tests + live ESP8266EX & Office Buoy AHT20 |
| [`buoy/`](buoy/) | Multi-Buoy local-LAN UDP coordinator (`display_alert`, `sync_ack`, `clear_alert`, `display_personality`, receipt dedupe) | `4/4` host tests + live physical Office Buoy |
| [`outbox/`](outbox/) | Packed little-endian IEEE CRC-32 atomic `qnx6` checkpoint (v3, reads v2) + bounded durable outbox & reconnect HTTP reconciliation | `4/4` suites + live QNX OS reboot recovery |
| [`light/`](light/) | Standalone local-LAN light test fixture outside the daemon (Philips Hue Bridge & local HA REST) | `3/3` host tests + QNX cross-compiled |
| [`probe/`](probe/) | Minimal native QNX 8.0 `ChannelCreate` / `SIGEV_PULSE_PRIO_INHERIT` / stale-pulse drop proof probe | Verified live on QNX 8.0 (`x86_64`, `aarch64le`) |
| [`weather_ingress/`](weather_ingress/) | Zero-dependency stdlib Python 3 low-priority (`os.nice(10)`) Downtown Halifax Ambient Weather ingress with bounded HTTP timeouts | `5/5` tests + live on QNX 8.0 Python 3.14 |
| [`harness/`](harness/) | Native QNX 8.0 7-scenario timing & continuity fault-matrix harness (`run_fault_matrix_qnx.py`) & physical slice gate (`verify_physical_slice.py`) | `7/7` fault scenarios passed on QNX 8.0 |
| [`qemu/`](qemu/) | Ubuntu 24.04 Docker container hosting QNX SDP 8.0 + headless x86_64 QEMU Quickstart guest (`./qnx doctor\|install\|boot`) | Live QNX 8.0 guest + reboot tested |

## Host Tests & QNX Cross-Builds

```bash
# Host C99 & Python unit/integration suites
make -C qnx/ingress test
make -C qnx/buoy test
make -C qnx/light test
make -C qnx/outbox test
python3 -m unittest discover -s qnx/weather_ingress -v

# Native QNX 8.0 x86_64 & aarch64le builds (inside qnx/qemu SDP container)
source /root/qnx800/qnxsdp-env.sh
for dir in probe ingress buoy light outbox daemon; do
  make -C "qnx/$dir" x86_64 aarch64le
done

# One-command gateway-hung isolation rehearsal against a running QNX 8.0 guest
scripts/qnx-rehearsal.sh qnxuser@GUEST_IP > report.json
```

See [docs/qnx-technologies.md](../docs/qnx-technologies.md) for the line-by-line QNX primitive map and [docs/codelab-qnx-slow-fetch-vs-rule.md](../docs/codelab-qnx-slow-fetch-vs-rule.md) for the step-by-step QNX 8.0 tutorial.
