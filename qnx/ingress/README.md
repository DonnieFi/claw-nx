# claw-nx QNX Sensor Ingress (`claw-nx-pxl.4`)

Pure C99, zero-dependency UDP sensor ingress library and daemon targeting QNX 8.0 (`io-sock`, `poll`, `CLOCK_MONOTONIC`, `slog2`, priority separation) and Linux host verification.

## What it does

- Accepts compact canonical `protocol/v1` `sensor_observation` UDP frames (`<= 2048` bytes).
- Verifies constant-time HMAC-SHA256 (`hmac_sha256.{h,c}`) and peer/key/entity binding (`esp8266.office.1` -> `room.office.dht11`).
- Translates sender monotonic age (`sent_mono_ms - observed_mono_ms`) into QNX's local `CLOCK_MONOTONIC` domain before feeding `engine/src/clawx_engine.c`.
- Detects silence past `freshness_ttl_ms` via bounded `poll()` and marks the room sensor `unavailable` (never inferring cooling).
- On QNX (`__QNX__`), lowers scheduling priority to `10` (below rule/timer workers) and logs structured events to `slog2` buffer `clawx_ingress`.
- Reads the shared HMAC secret strictly from an environment variable (`CLAWX_ESP8266_SECRET` by default), never CLI flags or tracked files.

## Host tests (Linux)

```bash
make -C qnx/ingress test
```

## QNX 8.0 cross-build (SDP `qcc`)

```bash
source /root/qnx800/qnxsdp-env.sh
make -C qnx/ingress x86_64 aarch64le
```

## Running on QNX 8.0 target

```sh
CLAWX_ESP8266_SECRET='<shared-secret>' ./clawx_sensor_ingress_x86_64 \
  --port 41234 --peer esp8266.office.1 --entity room.office.dht11 --key-id esp8266-office
```

## Verification status

- Standalone `clawx_sensor_ingress` validates UDP intake, HMAC auth, age translation, and staleness detection against a local engine instance; full multi-timer QNX orchestration (`WARN1_SUSTAIN`, `ACK_DEADLINE`, `WARN2_PERSIST`) lives in the `/dev/clawx` rule daemon (`claw-nx-pxl.13`).
- Host C99 unit + UDP loopback tests and QNX SDP 8.0 `x86_64` / `aarch64le` cross-builds are run during development.
- Bead `claw-nx-pxl.4` stays `in_progress` until live physical ESP8266 + DHT11 UDP observations are captured and verified on the QNX target (disconnect -> `unavailable`, reconnect -> restored).
