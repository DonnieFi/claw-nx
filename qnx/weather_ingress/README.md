# claw-nx Outdoor Weather Ingress (`claw-nx-pxl.21`)

Standalone, zero-dependency, lower-priority outdoor weather ingress process for the permitted neighbor Ambient Weather station (`RobieandNorth`, Halifax North End).

## Design

- **Zero external packages:** Uses only the Python 3 standard library (`urllib.request`, `hmac`, `hashlib`, `socket`, `json`, `time.monotonic`) so it runs identically on Linux hosts and on QNX 8.0 (`apk add python3`).
- **Process isolation:** Runs as a separate lower-priority process (`os.nice(10)`) with strict bounded HTTP timeouts (`--http-timeout`, default `5.0s`) and response size caps (`64 KiB`) so a stalled WAN fetch never blocks indoor QNX rule evaluation.
- **Faithful age & staleness:** Preserves exact station age (`sent_mono_ms - observed_mono_ms`) across reboots/early boot so QNX's `CLOCK_MONOTONIC` freshness check immediately marks old reports stale/unknown. Never substitutes another station, forecast API, or model wind.
- **Credential safety:** Reads `WEATHER_APP_KEY` and `WEATHER_STATION_KEY` from environment variables or the gitignored `.env`, and the HMAC signing secret from `CLAWX_WEATHER_SECRET` (never CLI args, never logged, never committed).

## Running tests

```bash
python3 -m unittest discover -s qnx/weather_ingress -v
```

*(When `qnx/ingress/build/clawx_sensor_ingress` is built, the test suite also sends a live signed UDP frame from Python to the compiled C99 QNX ingress daemon and verifies cross-language HMAC + milli-degree parsing end-to-end.)*

## Running manually

```bash
CLAWX_WEATHER_SECRET='<shared-secret>' python3 qnx/weather_ingress/weather_ingress.py \
  --qnx-ip 192.168.122.158 --qnx-port 41234 --once
```

## Verification status

- Unit, mock-HTTP (fresh, stale, missing station, stalled timeout), and C99 UDP cross-language integration tests run on the Linux host.
- Bead `claw-nx-pxl.21` stays `in_progress` until this ingress process runs live on the QNX 8.0 target alongside `claw-nx-pxl.13`.
