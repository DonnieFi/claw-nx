# claw-nx

QNX as RTOS layer for OpenClaw: deterministic sensor handling, fault overrides, and ESP8266 bridge alongside Claw Buoy / OpenClaw nodes.

This is the QNX Global Hackathon entry. The private GitHub repo [DonnieFi/claw-nx](https://github.com/DonnieFi/claw-nx) is the source of truth. The local checkout on deba is `/mnt/adata/opt/claw-nx`.

## Architecture

See [docs/architecture.md](docs/architecture.md) for the intended layout: QNX 8.0 on a Raspberry Pi, direct DHT11 handling, an ESP8266 bridge, continuity with Claw Buoy, and explicit fault overrides.

## Tasks

Work is tracked with Beads in this checkout (`bd`).
