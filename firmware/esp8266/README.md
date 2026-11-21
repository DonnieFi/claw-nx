# ESP8266 + DHT22 Sensor Firmware (`claw-nx-pxl.4`)

Minimal Arduino/ESP8266 sketch that reads a DHT22 sensor and transmits HMAC-SHA256 signed `protocol/v1` `sensor_observation` UDP frames directly to the QNX 8.0 sensor ingress daemon (`qnx/ingress/`).

## Wiring (NodeMCU / Wemos D1 mini)

| DHT22 Pin | ESP8266 Pin |
| --- | --- |
| VCC | `3V3` |
| DATA | `D4` (`GPIO2`, configurable via `DHT_PIN` in `secrets.h`) |
| GND | `GND` |

## Setup & Flash

1. Copy `secrets.h.example` to `secrets.h` (gitignored) and set your local Wi-Fi SSID/password, QNX target IP (`QNX_TARGET_IP`), and shared `CLAWX_HMAC_SECRET`.
2. Install the ESP8266 Arduino board package (`esp8266:esp8266`) and the Adafruit `DHT sensor library`.
3. Compile and flash `clawx_dht11.ino` over USB serial, using the port for the intended board (the tested board was `/dev/ttyUSB1` on deba). Arduino CLI expects a sketch folder matching the `.ino` filename; the tested build used a temporary `clawx_dht11/` folder.
4. At 115200 baud, check the `DHT temperature_c=... humidity_pct=...` serial output. Sensor sampling and serial output continue without Wi-Fi; QNX delivery still needs a reachable target and a matching ingress HMAC key.

## Protocol & Reliability Notes

- Uses built-in ESP8266 BearSSL (`<bearssl/bearssl_hmac.h>`) to sign canonical sorted-key JSON matching `protocol/v1` and `qnx/ingress/sensor_ingress.c`.
- Generates a fresh `boot_id` on every power cycle and starts `seq` at `1`, so QNX detects reboots cleanly without dropping post-reboot readings or treating silence as cooling.
- After 3 consecutive DHT22 read failures, emits `"quality":"unavailable"` so QNX distinguishes sensor hardware fault from Wi-Fi/power disconnect.
- Does not require WAN or NTP to operate.

## Verification status

- **Closed (`claw-nx-pxl.4`, 2026-11-21):** Physical ESP8266EX (`MAC 24:4c:ab:51:c7:17`, `/dev/ttyUSB1`) with DHT22 on D4/GPIO2 compiled and flashed with ESP8266 Arduino core `3.1.2`, joined the local Wi-Fi LAN (`192.168.1.78`), and delivered BearSSL HMAC-SHA256 signed `protocol/v1` UDP frames (`619–621 B`) via host UDP forwarding on `deba` (`192.168.1.176:41234 -> 192.168.122.158:41234`) into `clawx_sensor_ingress_x86_64` on the live QNX 8.0.0 `x86_64` guest (`192.168.122.158:41234`):
  - **Live readings ingested on QNX (`slog2info` buffer `clawx_ingress`):** `boot=esp-51c717-820c2639 seq=19..21 temp_mc=25200 (25.2°C) hum_mpct=41400..41600 (41.4–41.6% RH) state=normal`.
  - **Disconnect -> `unavailable` (`30 s` TTL):** Pausing UDP delivery for `30.12 s` triggered `action=4 (CLAWX_ACT_BUOY_UNAVAILABLE) state=unavailable` on QNX without inventing cooling.
  - **Reconnect -> fresh recovery:** Resuming UDP delivery (`seq=28..29 temp_mc=25200 hum_mpct=41400..41500`) restored `state=normal` and emitted `action=3 (CLAWX_ACT_BUOY_CLEAR)`.
- *(Note: The `room.office.dht11` string is the canonical `protocol/v1` entity identifier across fixtures and keyring configuration.)*
