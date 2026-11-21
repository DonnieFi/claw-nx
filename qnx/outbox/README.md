# claw-nx QNX Durable Outbox & Lifecycle Persistence (`claw-nx-pxl.14`)

Pure C99, zero-dependency persistence and upstream reconciliation library targeting a QNX 8.0 **`qnx6` persistent partition** (never `tmpfs` in production; see `docs/qnx-guide.md` §7.3).

## Design Guarantees

- **Non-blocking rule path:** `clawx_outbox_enqueue()` is strictly O(1) in-memory and never touches disk or sockets.
- **Explicit durability boundary:** `durable_seq` advances **only** after `clawx_outbox_sync_disk()` writes `state.bin.tmp` and `outbox.bin.tmp`, calls `fsync()` on file + directory, and atomically renames over `state.bin` / `outbox.bin` with IEEE CRC-32 checksums.
- **Bounded storage & overload policy:** Enforces both `CLAWX_OUTBOX_MAX_ENTRIES` (`64`) and `max_disk_bytes` (`128 KiB` default). When full or encountering `ENOSPC`, sheds the oldest non-urgent telemetry first while preserving active alerts and counting drops explicitly.
- **Reconnect snapshot & obsolete urgent suppression:** On reconnect to `bridge/`, `clawx_outbox_flush_http()` suppresses queued urgent escalations for recovered or older incidents, sends a signed `protocol/v1` `state_snapshot` (`suppress_obsolete_urgent: true`) first, and drains remaining history over bounded non-blocking HTTP `POST /ingest`.

## Host tests & QNX cross-compile

```bash
make -C qnx/outbox test
# Inside QNX SDP 8.0 container:
source /root/qnx800/qnxsdp-env.sh
make -C qnx/outbox x86_64 aarch64le
```

## QNX target storage note

Mount a dedicated `qnx6` partition (`mkqnx6fs` + `mount -t qnx6 ... /var/clawx` with `waitfor /var/clawx` in `post_startup.sh`) and pass `--state-dir /var/clawx` to the QNX `/dev/clawx` daemon (`claw-nx-pxl.13`). Bead `claw-nx-pxl.14` stays `in_progress` until verified across a real QNX 8.0 target restart.
