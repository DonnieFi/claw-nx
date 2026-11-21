# ESP8266 + DHT11 Sensor Firmware (`claw-nx-pxl.4`)

Minimal Arduino/ESP8266 sketch that reads a DHT11 sensor and transmits HMAC-SHA256 signed `protocol/v1` `sensor_observation` UDP frames directly to the QNX 8.0 sensor ingress daemon (`qnx/ingress/`).

## Wiring (NodeMCU / Wemos D1 mini)

| DHT11 Pin | ESP8266 Pin |
| --- | --- |
| VCC | `3V3` |
| DATA | `D4` (`GPIO2`, configurable via `DHT_PIN` in `secrets.h`) |
| GND | `GND` |

## Setup & Flash

1. Copy `secrets.h.example` to `secrets.h` (gitignored) and set your local Wi-Fi SSID/password, QNX target IP (`QNX_TARGET_IP`), and shared `CLAWX_HMAC_SECRET`.
2. Install the ESP8266 Arduino board package (`esp8266:esp8266`) and the Adafruit `DHT sensor library`.
3. Flash `clawx_dht11.ino` over USB serial (for example `/dev/ttyUSB0` on Linux).

## Protocol & Reliability Notes

- Uses built-in ESP8266 BearSSL (`<bearssl/bearssl_hmac.h>`) to sign canonical sorted-key JSON matching `protocol/v1` and `qnx/ingress/sensor_ingress.c`.
- Generates a fresh `boot_id` on every power cycle and starts `seq` at `1`, so QNX detects reboots cleanly without dropping post-reboot readings or treating silence as cooling.
- After 3 consecutive DHT11 read failures, emits `"quality":"unavailable"` so QNX distinguishes sensor hardware fault from Wi-Fi/power disconnect.
- Does not require WAN or NTP to operate.

## Verification status

- Firmware code is ready for flashing once the physical ESP8266 + DHT11 device is confirmed and flashed; live end-to-end readings into QNX remain pending to close `claw-nx-pxl.4`.
