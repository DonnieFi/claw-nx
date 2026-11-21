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
5. In `claw_box_display.c`, call `claw_buoy_qnx_send_ack()` on the press-down ACK button tap when a QNX alert is active, and optionally call `claw_buoy_qnx_send_aht20(temperature, humidity, sensor_valid)` on AHT20 updates.
6. Build & flash from `/mnt/adata/opt/trap/firmware/esp-openclaw-node/examples/esp32-node`:
   ```bash
   . "$IDF_PATH/export.sh"
   idf.py -B build-claw-box -D SDKCONFIG=sdkconfig.claw-box \
     -D 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.claw-box.defaults' build
   idf.py -B build-claw-box -p /dev/ttyUSB0 flash monitor
   ```

## Verification Status

- QNX coordinator side (`qnx/buoy/`) is host-tested (including 2-Buoy offline alert + cross-Buoy ACK sync UDP loopback and byte-for-byte `protocol/v1` fixture parity) and cross-compiled for QNX 8.0 `x86_64` and `aarch64le`.
- Bead `claw-nx-pxl.5` stays `in_progress` until this bridge is compiled/flashed onto the physical Claw Buoy via ESP-IDF 5.4.2 and verified with OpenClaw disconnected.
