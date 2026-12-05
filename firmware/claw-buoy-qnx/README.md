# Claw Buoy Local-LAN QNX Bridge (`claw-nx-pxl.5`)

Drop-in ESP-IDF 5.4.2 C module that adds authenticated QNX 8.0 local-LAN alerts, applied receipts, and touchscreen ACK transmission to the existing Claw Buoy firmware (`/mnt/adata/opt/trap`) without replacing or breaking existing OpenClaw node features.

## Prior Work vs. New Hackathon Work

- **Prior work (`/mnt/adata/opt/trap`):** ESP32-WROOM Claw Buoy hardware, ILI9341/XPT2046 LVGL display UI, AHT20 I²C temperature/humidity sensor, touch calibration, overnight backlight control, and `esp-openclaw-node` Gateway integration (`display.text`, `display.update`, `display.state`).
- **New hackathon work (`claw-nx`):** `claw_buoy_qnx_lan.{h,c}` + `qnx/buoy/` QNX coordinator — authenticated local-LAN UDP alert channel (`protocol/v1`, constant-time HMAC-SHA256 via ESP-IDF `mbedtls/md.h`) that wakes the display, renders authoritative QNX alert states (`warning_1`, `warning_2`, `room_incident` vs `weather`, `unavailable`), sends signed `command_receipt` (`stage: "applied"`), and transmits signed `ack_event` frames back to QNX even when OpenClaw Gateway or WAN is disconnected.

## Integration into `/mnt/adata/opt/trap`

1. Copy `claw_buoy_qnx_lan.h` and `claw_buoy_qnx_lan.c` into:
   `/mnt/adata/opt/trap/firmware/esp-openclaw-node/examples/esp32-node/main/`
2. Add `claw_buoy_qnx_lan.c` to `SRCS` in `main/CMakeLists.txt`.
3. Add the `BUOY_QNX_*` and `BUOY_LOCAL_*` defines from `qnx_buoy_config.h.example` into your untracked `private_buoy_config.h`.
4. In `app_main.c`, call `claw_buoy_qnx_lan_start(&qnx_cfg)` right after `claw_box_display_start(s_node)` (wiring `on_alert` to update the display banner and wake the backlight).
5. In `claw_box_display.c`, call `claw_buoy_qnx_send_ack()` on the press-down ACK button tap when a QNX alert is active.
6. In `esp_openclaw_node_example_aht20_node_cmd.c`, call `claw_buoy_qnx_send_aht20(temperature, humidity, true)` right after `claw_box_display_sensor(temperature, humidity)` (and `claw_buoy_qnx_send_aht20(0.0, 0.0, false)` on read error) with a 15 s sensor poll interval (well inside the 45 s `freshness_ttl_ms`) so live AHT20 observations stream through QNX 8.0 into OpenClaw Bridge SQLite continuously alongside `esp-openclaw-node`.
7. In `esp_openclaw_node_example_saved_session_reconnect.c`, ensure saved-session reconnect retries on all `ESP_OPENCLAW_NODE_EVENT_CONNECT_FAILED` reasons except `ESP_OPENCLAW_NODE_CONNECT_FAILURE_CANCELED` (with a 3 s retry delay) so the Buoy automatically reconnects if `openclaw-gateway.service` restarts mid-handshake.
8. Build & flash from `/mnt/adata/opt/trap/firmware/esp-openclaw-node/examples/esp32-node`:
   ```bash
   . "$IDF_PATH/export.sh"
   idf.py -B build-claw-box -D SDKCONFIG=sdkconfig.claw-box \
     -D 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.claw-box.defaults' build
   idf.py -B build-claw-box -p /dev/ttyUSB0 flash monitor
   ```

## Verification Status (`claw-nx-pxl.5` — CLOSED)

- QNX coordinator side (`qnx/buoy/`) is host-tested (including 2-Buoy offline alert + cross-Buoy ACK sync UDP loopback and byte-for-byte `protocol/v1` fixture parity) and cross-compiled for QNX 8.0 `x86_64` and `aarch64le`.
- Integrated into `/mnt/adata/opt/trap` alongside `esp-openclaw-node`, compiled with ESP-IDF v5.4.2 (`esp_openclaw_node_esp32.bin`, ELF SHA256 `aee9d4e8e...`), and flashed to the physical Office Buoy (`ESP32-D0WD-V3` rev `v3.1`, MAC `d8:13:2a:2e:84:28`, IP `192.168.1.190`, OpenClaw node `5cce14997cf0ea779ddafb2f4a8887d26d02f248f9a665bbd5224b754650bbb9`) on `/dev/ttyUSB0`.
- Proven live against the QNX 8.0 guest (`192.168.122.158`, `target_caveat=QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT`):
  1. **Physical screen & touch ACK (`event_id=106`):** QNX dispatched signed `display_alert` (`cmd-ev106-rev1-buoy.office.1-display_alert`), Buoy rendered the alert on its ILI9341 screen and returned signed `command_receipt` (`rcpt-ev106-rev1-1`, `stage: "applied"`), physical XPT2046 touchscreen tap returned signed `ack_event` (`ack-ev106-1`, `boot_id: "buoy-4da4e2be"`, `seq: 1`, `rtt_ms=4038`), and QNX transitioned to `acked=true` and fanned out `sync_ack` (`cmd-ev106-rev2-buoy.office.1-sync_ack` -> `rcpt-ev106-rev2-2`, `stage: "applied"`).
  2. **Disconnected OpenClaw proof (`event_id=111`):** With OpenClaw disconnected on the Buoy (`gateway disconnect` -> `W (4875) app_main: OpenClaw disconnected: reason=0 local_err=ESP_OK`), QNX dispatched `cmd-ev111-rev1-buoy.office.1-display_alert` -> Buoy returned `rcpt-ev111-rev1-1` (`stage: "applied"`, `rtt_ms=1`) -> local ACK returned signed `ack-ev111-1` (`boot_id: "buoy-bc8f35fc"`, `seq: 1`, `rtt_ms=282`) -> QNX transitioned to `acked=true` and sent `cmd-ev111-rev2-buoy.office.1-sync_ack` -> Buoy returned `rcpt-ev111-rev2-2` (`stage: "applied"`).
  3. **Second Buoy note:** Only one physical Office Buoy (`192.168.1.190`) is present in the hardware environment; there is no second physical Office Buoy.
