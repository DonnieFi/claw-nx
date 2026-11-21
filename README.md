# claw-nx

[![Stars](https://img.shields.io/github/stars/DonnieFi/claw-nx?style=flat-square&logo=github)](https://github.com/DonnieFi/claw-nx/stargazers)
[![Forks](https://img.shields.io/github/forks/DonnieFi/claw-nx?style=flat-square&logo=github)](https://github.com/DonnieFi/claw-nx/network/members)
[![Issues](https://img.shields.io/github/issues/DonnieFi/claw-nx?style=flat-square)](https://github.com/DonnieFi/claw-nx/issues)
[![License](https://img.shields.io/github/license/DonnieFi/claw-nx?style=flat-square)](https://github.com/DonnieFi/claw-nx)
[![Hackathon](https://img.shields.io/badge/QNX%20Global%20Hackathon-2026-FF443A?style=flat-square)](https://qnx.devpost.com/)
[![OpenClaw](https://img.shields.io/badge/OpenClaw-family-FF443A?style=flat-square)](https://github.com/openclaw/openclaw)
[![QNX](https://img.shields.io/badge/QNX-8.0-black?style=flat-square)](https://www.qnx.com/)
[![ESP32](https://img.shields.io/badge/ESP32-Claw%20Buoy-blue?style=flat-square)](https://github.com/DonnieFi/claw-buoy)
[![Raspberry Pi](https://img.shields.io/badge/Raspberry%20Pi-4-C51A4A?style=flat-square&logo=raspberry-pi)](https://www.raspberrypi.com/)

**QNX connects the devices. OpenClaw connects the possibilities.**

claw-nx is a home-device orchestrator pairing QNX 8.0 with [OpenClaw](https://github.com/openclaw/openclaw). QNX brings additional sensors and microcontrollers into the agent's world, coordinates devices locally, and executes explicit rules without an LLM call. OpenClaw adds service integrations, conversation, reasoning, and personality.

[Claw Buoy](https://github.com/DonnieFi/claw-buoy), an ESP32 touchscreen companion, gives that partnership a face: lobster Dex mascots that react to the house and carry messages between rooms.

**Status (2026-11-20):** Core software foundation landed (`protocol/v1/`, pure C99 rule engine in `engine/`, zero-dependency OpenClaw SQLite adapter + Control Tower Console + clean-host installer in `bridge/`, and [docs/storyboard.md](docs/storyboard.md)), and the QNX 8.0 QEMU guest boots headless on `virbr0` (`192.168.122.158`). The QNX IPC runtime (`claw-nx-pxl.13`), durable outbox (`.14`), direct Buoy listener (`.5`), ESP8266 ingress (`.4`), local light actuator (`.15`), and live QNX weather ingress (`.21`) are next under epic `claw-nx-pxl`.

![claw-nx banner](banner.png)

## Each makes the other more capable

An ESP8266 with a DHT11 is not an OpenClaw node in this setup. A QNX adapter makes its observations available alongside an existing Buoy's readings. QNX can use both to coordinate local behavior; OpenClaw can query them, explain events, and connect those events to external services.

In the other direction, OpenClaw gives the QNX-managed devices access to configured integrations such as Discord and Home Assistant lighting. Local collection, rules, acknowledgment, and default mascot behavior continue without the agent. Network-dependent actions retain their network dependencies.

| Component | Responsibility |
| --- | --- |
| ESP8266 + DHT11 | Additional room temperature/humidity observations |
| Neighbor weather station | Outdoor temperature and humidity, with permission, as context for indoor heat |
| QNX Pi | Device adapters, live state, timed rules, alert lifecycle, local coordination, durable event outbox |
| Claw Buoys | Local display, lobster characters, touch acknowledgment; existing OpenClaw features |
| OpenClaw adapter | Device inventory, state/history projection, validated requests and agent tools |
| OpenClaw | Conversation, optional generated personality, explanations and service coordination |

## The demo: a room gets too warm

A room sensor reports a sustained temperature condition. QNX compares it with the neighbor weather station when that outdoor reading is fresh. Indoor heat while it is cooler outside is a room incident. Indoor and outdoor both hot is weather: the Buoys can still show heat, and service escalation is labeled weather instead of a room fault. A missing outdoor reading leaves the indoor rule unchanged. QNX immediately sends a built-in lobster alert directly to the Buoys over local Wi-Fi. An acknowledgment on any Buoy updates all of them.

- **First warning:** temperature-and-duration rule fires; a 15-second acknowledgment window begins.
- **Acknowledged:** displays confirm someone has seen the alert; temperature monitoring continues.
- **Unacknowledged:** QNX escalates to OpenClaw for a Discord message and a Home Assistant light flash.
- **Second warning:** a higher-temperature or persistent-temperature rule dispatches all configured alert paths without another acknowledgment wait.
- **Cooling:** sustained cooling below a recovery threshold restores normal displays automatically. Missing readings produce an unavailable state rather than a recovery.

OpenClaw can supply an expressive lobster response within a 15-second personality deadline. The local presentation is already visible. QNX rejects late responses that no longer match the active event. Cached characters and routine rules need no LLM tokens; generating fresh personality does.

Finally, ask OpenClaw: **“What happened in that room?”** Its adapter should expose the readings, acknowledgment, escalation, and recovery as queryable evidence.

This is an environmental-alert demonstration. Temperature does not establish whether an unconnected heater is switched on. Acknowledgment confirms receipt, not safety.

## Two paths, one event

```text
ESP8266 + DHT11 ── indoor obs ──┐
Neighbor station ── outdoor obs ┼──> QNX Pi
                                     │
                    ┌────────────────┴─────────────────┐
                    ▼                                  ▼
            Direct local Wi-Fi                  OpenClaw adapter
              Claw Buoys                        state + event history
          mascot / acknowledgment                      │
                    │                               OpenClaw
                    └──────────> QNX             /      |       \
                                            Discord  HA lights  reasoning
```

The local alert path bypasses the OpenClaw gateway. QNX owns decisions and deadlines; Wi-Fi delivery and remote services have variable latency. The demo will measure detection, display, acknowledgment and service delivery separately rather than claim unproven end-to-end guarantees.

QNX buffers upstream events during disconnection. On recovery the adapter reconciles current state and history without replaying obsolete light flashes or messages. Agent requests carry event identity, revision and expiry.

## Control tower console

A planned OpenClaw-connected instrument panel will make the partnership visible: room telemetry, a device rack, active warnings with acknowledgment countdowns, local response status, service delivery outcomes, and a chronological event log. Expand a device or incident for details.

The visual direction is an original retro-futurist console: dark charcoal, phosphor-green instrumentation, amber warnings, restrained CRT effects, and lobster Dex portraits. Separate indicators show QNX local-control health and OpenClaw service reach. Stale readings and disconnected views remain explicit.

The console will read the adapter's state and event history; QNX retains rule authority. Embedding inside OpenClaw depends on the installed version's capabilities; a companion web interface is the fallback. This is planned UI, not a working dashboard yet.

## Build scope

Start with one Raspberry Pi running QNX 8.0, one ESP8266/DHT11 sensor and the assembled Office Buoy. The neighbor weather station is a second observation once they share a station ID or local API. It is not required for the first indoor alert slice. Add a second Buoy to demonstrate cross-room acknowledgment; the intended home setup has two or three. The Pi's QNX image, networking support and device transports must be validated before implementation.

The implementation is tracked in Beads under **`claw-nx-pxl`**: target validation, protocol contracts, sensor integration, direct Buoy control, QNX lifecycle, OpenClaw adapter, service/personality integration and demonstration evidence. Run `bd ready` for actionable work.

## QNX Global Hackathon 2026

Built for the [QNX Global Hackathon](https://qnx.devpost.com/), with a published submission deadline of **December 15, 2026, 2 p.m. EST**. Planned category: **Robotics & Medical**, emphasizing local timing and reliability; final fit depends on the working implementation.

The submission will need reproducible QNX 8.0 build/run instructions, a public open-source repository, and a public demonstration video under three minutes. See the [official rules](https://qnx.devpost.com/rules).

Our engineering goals are visible QNX execution and timing evidence, a reusable OpenClaw integration, clear device contracts, and a complete interaction with personality. Any simulated input or accelerated footage will be labeled.

The implementation plan includes deliberate QNX message passing and scheduling choices, with network delivery and logging isolated from alert evaluation. Timing evidence will include load and upstream-disconnection tests. These are planned verification goals, not completed benchmarks.

Reference: [Devpost QNX build session with John Hanam](https://www.youtube.com/watch?v=wED19xeEhUg), particularly the technical implementation discussion around 41 minutes.

## Working in this repo

Start with [`AGENTS.md`](AGENTS.md): it carries the project context, which skills to load, the environment,
and the red lines. Tasks live in beads under the `claw-nx-pxl` epic; `bd ready` lists what can be picked up.

| Path | What it is |
| --- | --- |
| [`docs/qnx-guide.md`](docs/qnx-guide.md) | Operating QNX 8.0: licensing, targets, apk, build routes, porting, hardware, images, agents on target |
| [`docs/qnx-code.md`](docs/qnx-code.md) | Code patterns from real QNX sources: resource managers, pulses and timers, libcamapi, Screen + EGL, actual port patches |
| [`docs/architecture.md`](docs/architecture.md) | Ownership, alert lifecycle, device contracts, evidence limits |
| [`qnx/qemu/`](qnx/qemu) | QNX 8.0 x86_64 QEMU target in an Ubuntu container: `Dockerfile`, `compose.yaml`, the `qnx` helper and host checks |
| `bridge/` | Reserved for the OpenClaw-side adapter |
| `weather.py` | Host probe for the neighbour weather station used as outdoor context |

What is actually working, as of 2026-11-20:

| Area | State |
| --- | --- |
| QNX host container, QEMU, bridge, SDP 8.0, Quickstart image | Built & verified; `./qnx doctor` passes and QNX 8.0 x86_64 guest boots headless (`192.168.122.158` on `virbr0`, awaiting SSH key for native IPC probe) |
| Protocol v1 contracts & fixtures ([`protocol/v1/`](protocol/v1)) | Implemented & verified (`25/25` fixtures/scenarios, Python/Node HMAC-SHA256 parity) |
| Pure C99 alert state machine ([`engine/`](engine)) | Implemented & verified (`-std=c99 -Werror`, virtual-clock test suites passing) |
| OpenClaw SQLite adapter, Control Tower Console & clean-host package ([`bridge/`](bridge)) | Implemented & verified on Node v26.13.0 (built-in `node:sqlite`, original SVG Dex portraits, second-device extension example) |
| QNX IPC daemon, durable outbox & physical hardware integrations | Next (`.2` probe → `.13`, `.14`, `.4`, `.5`, `.15`, `.21`) |

`qnx/qemu/var/` is the container's `/root` and is gitignored: SDP, license material and images live
there and are never committed.

## Design and research

- [Architecture](docs/architecture.md)
- [Using QNX 8.0 — a working guide for the home lab](docs/qnx-guide.md): the practical layer over the
  QNX codelabs — targets, apk, building and porting, drivers and sensors, images and boot, agents on the
  target, and what to verify before trusting any QNX claim.
- [QNX code: the patterns that actually compile](docs/qnx-code.md): resource managers, pulses and timers,
  the camera API, Screen + EGL presentation, and what a real QNX patch looks like.

Project-owned code is [MIT licensed](LICENSE). Claw Buoy and upstream dependencies retain their own licenses.
