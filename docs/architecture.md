# claw-nx architecture

claw-nx puts QNX 8.0 on a Raspberry Pi as a real-time layer beside OpenClaw. The Pi is responsible for work that should not depend on best-effort Linux userspace timing: sensor sampling, fault detection, and overrides when a node or link fails.

This is the intended shape of the QNX Global Hackathon entry. It is not a description of running code yet.

## Layers

**QNX on the Pi.** A QNX process owns deterministic I/O. Direct DHT11 handling lives here so temperature and humidity are sampled on a known schedule, with missed or out-of-range readings treated as faults rather than dropped quietly.

**ESP8266 bridge.** A small Wi-Fi bridge carries telemetry and commands between the QNX layer and the existing OpenClaw node network, including ESP OpenClaw Node style devices. The bridge is a transport, not a second source of truth for sensor state.

**Claw Buoy continuity.** Claw Buoy remains the desk-side OpenClaw companion (screen, mascot, and its own environmental reading). claw-nx should interoperate with that world instead of replacing it. Shared events and health should stay meaningful if the buoy, a node, or the Pi is offline.

**Fault overrides.** When the DHT11, the bridge, a node, or the OpenClaw gateway fails or goes silent, the QNX layer applies explicit overrides: fail the reading, hold last-known only where that is safe, and surface the fault. Silent fallback is not the design.

## Intended tree

- `qnx/` — QNX applications and Raspberry Pi image work
- `bridge/` — ESP8266 bridge firmware
- `docs/` — architecture and later design notes

OpenClaw itself, Claw Buoy, and ESP OpenClaw Node stay in their own repositories.
