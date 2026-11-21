# claw-nx QNX Buoy Coordinator (`claw-nx-pxl.5`)

Pure C99, zero-dependency local-LAN Buoy coordinator targeting QNX 8.0 (`io-sock`, `poll`, `CLOCK_MONOTONIC`, `slog2`, network worker priority `10`) and Linux host tests.

## What it does

- Fans out signed canonical `protocol/v1` `actuator_command` frames (`display_alert`, `sync_ack`, `clear_alert`, `display_unavailable`, `display_personality`) to up to 4 registered Claw Buoy peers over local LAN UDP without OpenClaw or WAN.
- Verifies inbound Buoy `command_receipt` (`received` / `applied` / `rejected`, deduplicated by `receipt_id`) and `ack_event` frames using depth-aware JSON parsing, constant-time HMAC-SHA256 (`qnx/ingress/hmac_sha256.c`), and strict peer/key/entity binding.
- Tracks per-Buoy `(boot_id, seq)` to drop duplicate or out-of-order ACK replays while tolerating lost initial packets after a Buoy reboot.
- On valid `ack_event` from any Buoy, feeds `clawx_on_ack()` (cancelling `CLAWX_TIMER_ACK_DEADLINE`) and immediately fans out `sync_ack` to **all** registered Buoys.

*(Note: standalone `clawx_buoy_coord` validates ACK/receipt wire handling and fanout mechanics; live sensor-driven alerts link `buoy_bridge.c` directly into the `/dev/clawx` rule daemon in `claw-nx-pxl.13`.)*

## Host tests (Linux)

```bash
make -C qnx/buoy test
```

## QNX 8.0 cross-build (SDP `qcc`)

```bash
source /root/qnx800/qnxsdp-env.sh
make -C qnx/buoy x86_64 aarch64le
```

## Running on QNX 8.0 target

```sh
CLAWX_QNX_SECRET='<qnx-secret>' CLAWX_BUOY_OFFICE_SECRET='<buoy-secret>' \
  ./clawx_buoy_coord_x86_64 --port 41235 \
  --buoy buoy.office.1,buoy.office,buoy-office,192.168.122.50,41236,CLAWX_BUOY_OFFICE_SECRET
```

## Verification status

- Host C99 unit + 2-Buoy UDP loopback tests (including byte-for-byte parity with `protocol/v1` Python-signed fixtures) and QNX SDP 8.0 `x86_64`/`aarch64le` cross-builds are run during development.
- Bead `claw-nx-pxl.5` stays `in_progress` until a physical Claw Buoy (`/mnt/adata/opt/trap`) alerts and acknowledges over LAN with OpenClaw disconnected.
