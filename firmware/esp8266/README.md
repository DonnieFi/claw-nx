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

- On 2026-11-21, an ESP8266EX with a DHT22 on D4/GPIO2 produced three serial readings of 24.5 °C and 40.8–40.9% RH on deba. This verifies physical sensor acquisition, not calibration, Wi-Fi delivery, or QNX ingestion. The flashed diagnostic copy matches this sketch apart from its header comment. The legacy `room.office.dht11` identifier is a protocol identity, not a sensor type; changing it requires coordinated ingress configuration. Live QNX observations, disconnect-to-unavailable, and reconnect recovery remain pending for `claw-nx-pxl.4`.
