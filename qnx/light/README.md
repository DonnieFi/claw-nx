# claw-nx QNX Local LAN Light Actuator (`claw-nx-pxl.15`)

Pure C99, zero-dependency local-LAN light adapter targeting QNX 8.0 (`io-sock`, `poll`, `CLOCK_MONOTONIC`, `slog2`, priority `10`) and Linux host verification. Drives a local light directly without OpenClaw or WAN.

## Supported Local Backends

- **`hue`:** Direct local Philips Hue Bridge HTTP API (`PUT /api/<token>/lights/<id>/state`), rejecting Hue JSON `{"error":...}` payloads even on HTTP `200`.
- **`ha_local`:** Direct local-LAN Home Assistant REST API (`POST /api/services/light/turn_on` / `turn_off`, e.g. Penny's lamp on a local Zigbee hub) when OpenClaw and WAN are unavailable.

## Guarantees

- **Bounded non-blocking TCP/HTTP:** Enforces an overall `CLOCK_MONOTONIC` deadline (`100..5000 ms`) across `connect`, `send`, and `recv` so a dead bridge never stalls the caller.
- **Explicit disconnect & retry semantics:** Bounded retries (`0..3`) on transient network/5xx errors; never retries permanent 4xx/API errors; tracks `online` vs `disconnected` state explicitly.
- **Visual classification distinction:** Room incidents (`warning_1_escalated`) emit vivid red-orange; weather heat emits distinct amber; `warning_2` emits urgent red; recovery turns the indicator off.
- **Signed `protocol/v1` receipts:** Emits HMAC-SHA256 signed `command_receipt` (`stage: "applied"` vs `"rejected"`) without ever leaking auth tokens or HMAC secrets.

## Host tests (Linux)

```bash
make -C qnx/light test
```

## QNX 8.0 cross-build (SDP `qcc`)

```bash
source /root/qnx800/qnxsdp-env.sh
make -C qnx/light x86_64 aarch64le
```

## Verification status (`claw-nx-pxl.15` — CLOSED)

- Host C99 mock-HTTP tests (local HA Penny's lamp, Hue Bridge success & API error, bounded stall timeout, retry recovery, header-injection guard) and QNX SDP 8.0 `x86_64`/`aarch64le` cross-builds run during development.
- Proven live from QNX 8.0 guest (`192.168.122.158`, `/data/home/qnxuser/clawx/light/build/clawx_light_adapter_x86_64`, `target_caveat=QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT`) against LAN Home Assistant (`192.168.1.178:8123`, `--backend ha_local --target light.penny_s_lamp`, Hue bulb controlled by `ha_local`) with OpenClaw stopped and no WAN dependency:
  - `alert_room`: `HTTP 200` in `151.86 ms` (`attempts=1`, `stage=applied`, `reason=light_room_incident`, signed receipt `rcpt-light-ev201-rev1-1-12175452`).
  - `alert_weather`: `HTTP 200` in `138.57 ms` (`attempts=1`, `stage=applied`, `reason=light_weather_amber`, signed receipt `rcpt-light-ev201-rev2-1-12176009`).
  - `clear`: `HTTP 200` in `129.83 ms` (`attempts=1`, `stage=applied`, `reason=light_cleared`, signed receipt `rcpt-light-ev201-rev3-1-12176545`).
  - Bounded timeout/retry (`192.168.1.178:8124`, `--timeout-ms 300 --retries 2`): `attempts=3`, `http=0`, `stage=rejected`, `reason=bridge_unreachable` in `329.51 ms` (signed receipt `rcpt-light-ev202-rev1-1-12177087`), logged in QNX `slog2` buffer `clawx_light`.
