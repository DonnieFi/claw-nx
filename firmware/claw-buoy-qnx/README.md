# Claw Buoy on the QNX LAN

The existing [Claw Buoy](https://github.com/DonnieFi/claw-buoy) provides the touchscreen, AHT20 and OpenClaw connection. The QNX overlay adds signed LAN commands, applied receipts, local touch acknowledgment and sensor reporting. The two paths can reconnect independently.

## Build from a clean checkout

Use Git, GNU patch and ESP-IDF 5.4.2 on Linux. From the claw-nx root, choose a new output directory outside both repositories.

```bash
git clone https://github.com/DonnieFi/claw-buoy.git ../claw-buoy
firmware/claw-buoy-qnx/prepare.sh ../claw-buoy ../buoy-ready
cd ../buoy-ready/firmware/esp-openclaw-node/examples/esp32-node
. "$IDF_PATH/export.sh"
idf.py -B build-claw-box -D SDKCONFIG=sdkconfig.claw-box \
  -D 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.claw-box.defaults' build
```

The script exports only tracked firmware from `677cdbe3684c6de892941a63a85486d0b085e611`. It applies `compact.diff` (changes through local candidate `ab99b145576161adf31138208a8a0423ae5a4672`, including ESP-node #256 and #274) and `lan.diff` (display, ACK, reconnect and AHT20 integration), then copies the LAN module. Neither a local candidate branch nor a configured device is needed to build. The original licenses and attribution in Claw Buoy and the ESP-node snapshot apply.

## Configure a lab device

The default build leaves the LAN overlay disabled. Before building for a device, copy [the example](qnx_buoy_config.h.example) to `examples/esp32-node/private_buoy_config.h` in the prepared ESP-node tree. Keep private overrides and configured binaries outside source control. Set the coordinator address to the LAN host, match both peer IDs and key IDs, and configure distinct secrets shared with the daemon. Forward UDP 41234 (observations) and 41235 (Buoy frames) to the guest sensor and Buoy ports. The device listens on UDP 41236.

The compact handshake requests `hello-health-on-demand` and `hello-presence-self`. On an already paired node, check for approval of those two capabilities before expecting a smaller welcome message. Verify a successful `device.status` after reconnect. A successful build alone cannot establish reconnection or physical touch behavior.

## Historical device verification (`claw-nx-pxl.5` — CLOSED)

- QNX coordinator side (`qnx/buoy/`) is host-tested (including 2-Buoy offline alert + cross-Buoy ACK sync UDP loopback and byte-for-byte `protocol/v1` fixture parity) and cross-compiled for QNX 8.0 `x86_64` and `aarch64le`.
- Integrated into the local Claw Buoy checkout alongside `esp-openclaw-node`, compiled with ESP-IDF v5.4.2 (`esp_openclaw_node_esp32.bin`, ELF SHA256 `aee9d4e8e...`), and flashed to the physical Office Buoy (`ESP32-D0WD-V3` rev `v3.1`, MAC `d8:13:2a:2e:84:28`, IP `192.168.1.190`, OpenClaw node `5cce14997cf0ea779ddafb2f4a8887d26d02f248f9a665bbd5224b754650bbb9`) on `/dev/ttyUSB0`.
- Proven live against the QNX 8.0 guest (`192.168.122.158`, `target_caveat=QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT`):
  1. **Physical screen & touch ACK (`event_id=106`):** QNX dispatched signed `display_alert` (`cmd-ev106-rev1-buoy.office.1-display_alert`), Buoy rendered the alert on its ILI9341 screen and returned signed `command_receipt` (`rcpt-ev106-rev1-1`, `stage: "applied"`), physical XPT2046 touchscreen tap returned signed `ack_event` (`ack-ev106-1`, `boot_id: "buoy-4da4e2be"`, `seq: 1`, `rtt_ms=4038`), and QNX transitioned to `acked=true` and fanned out `sync_ack` (`cmd-ev106-rev2-buoy.office.1-sync_ack` -> `rcpt-ev106-rev2-2`, `stage: "applied"`).
  2. **Disconnected OpenClaw proof (`event_id=111`):** With OpenClaw disconnected on the Buoy (`gateway disconnect` -> `W (4875) app_main: OpenClaw disconnected: reason=0 local_err=ESP_OK`), QNX dispatched `cmd-ev111-rev1-buoy.office.1-display_alert` -> Buoy returned `rcpt-ev111-rev1-1` (`stage: "applied"`, `rtt_ms=1`) -> local ACK returned signed `ack-ev111-1` (`boot_id: "buoy-bc8f35fc"`, `seq: 1`, `rtt_ms=282`) -> QNX transitioned to `acked=true` and sent `cmd-ev111-rev2-buoy.office.1-sync_ack` -> Buoy returned `rcpt-ev111-rev2-2` (`stage: "applied"`).
  3. **Second Buoy note:** Only one physical Office Buoy (`192.168.1.190`) is present in the hardware environment; there is no second physical Office Buoy.
