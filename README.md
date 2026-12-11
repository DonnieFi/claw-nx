# claw-nx

[![Stars](https://img.shields.io/github/stars/DonnieFi/claw-nx?style=flat-square&logo=github)](https://github.com/DonnieFi/claw-nx/stargazers)
[![Forks](https://img.shields.io/github/forks/DonnieFi/claw-nx?style=flat-square&logo=github)](https://github.com/DonnieFi/claw-nx/network/members)
[![Issues](https://img.shields.io/github/issues/DonnieFi/claw-nx?style=flat-square&logo=github)](https://github.com/DonnieFi/claw-nx/issues)
[![License](https://img.shields.io/github/license/DonnieFi/claw-nx?style=flat-square)](LICENSE)
[![Hackathon](https://img.shields.io/badge/QNX%20Global%20Hackathon-2026-FF443A?style=flat-square)](https://qnx.devpost.com/)
[![OpenClaw](https://img.shields.io/badge/OpenClaw-family-FF443A?style=flat-square)](https://github.com/openclaw/openclaw)
[![QNX](https://img.shields.io/badge/QNX-8.0-black?style=flat-square)](https://www.qnx.com/)
[![ESP32](https://img.shields.io/badge/ESP32-Claw%20Buoy-blue?style=flat-square)](https://github.com/DonnieFi/claw-buoy)
[![Raspberry Pi](https://img.shields.io/badge/Raspberry%20Pi-5-C51A4A?style=flat-square&logo=raspberry-pi)](https://www.raspberrypi.com/)

**Kill the AI. The room still warns you.**
*QNX connects the devices. OpenClaw connects the possibilities.*

An office temperature warning should not wait for a language model. **QNX 8.0 always owns the decision.** A signed ESP8266 reading starts a local rule. A touchscreen tap can cancel its escalation deadline, even if the OpenClaw gateway cannot respond. When the gateway is available, [OpenClaw](https://github.com/openclaw/openclaw) can explain what happened from SQLite history and coordinate Discord and Home Assistant. It cannot veto a local alert.

**Why this matters in a home lab.** A delayed gateway can leave an operator wondering whether a warning was seen. QNX keeps the deadline and accepts the local tap. After reconnect, OpenClaw can use `clawx_room_state` and `clawx_event_history` to explain which event was acknowledged and how recent the available readings are. Missing samples stay unknown. Heat is the example rule. The device protocol, local acknowledgment and recovery path are reusable.

**Reproduce the outage.** On a dedicated [QNX 8.0 Quickstart VM](docs/codelab-qnx-slow-fetch-vs-rule.md), run `scripts/qnx-rehearsal.sh qnxuser@GUEST_IP > report.json` from the host. The [rehearsal](docs/fault-matrix-report.md) holds an HTTP response open while a simulated Buoy receives and acknowledges a warning. The old shared worker missed the 100 ms alert wait. With separate LAN output the alert **and** ACK completed in 0.827 ms in one QEMU loopback trial. This is not a physical Wi-Fi or hard real-time guarantee.

[Claw Buoy](https://github.com/DonnieFi/claw-buoy) (an ESP32 touchscreen companion with an AHT20 sensor) gives that partnership a face: original Lobster **Dex** portraits that react to the house and sync acknowledgments across rooms even when OpenClaw or WAN is offline.

![claw-nx banner](banner.png)

### QNX Global Hackathon 2026 — Judge & Bonus-Prize Quick Links

| Track / Prize | Artifact | What It Proves |
| --- | --- | --- |
| **Main Track: Robotics & Medical** | [docs/storyboard.md](docs/storyboard.md) · [docs/openclaw-live-trace.md](docs/openclaw-live-trace.md) | Real physical hardware (ESP8266EX+DHT22, ESP32 touchscreen Buoy with AHT20, Philips Hue lamp, live Downtown Halifax personal weather station) under deterministic QNX 8.0 supervision — not a pure simulation. Non-clinical, honest scope. |
| **Bonus: Best Codelab / Tutorial** | [docs/codelab-qnx-slow-fetch-vs-rule.md](docs/codelab-qnx-slow-fetch-vs-rule.md) | Step-by-step QNX 8.0 tutorial building `/dev/clawx`, `CLOCK_MONOTONIC` timer pulses, `PTHREAD_PRIO_INHERIT`, and an interactive shell sandbox (also served 100% offline at `/codelab.html`). |
| **Bonus: Best Use of QNX-Specific Technologies** | [docs/qnx-technologies.md](docs/qnx-technologies.md) · [docs/fault-matrix-report.md](docs/fault-matrix-report.md) | Line-mapped QNX 8.0 primitives (`ChannelCreate`, `resmgr_attach`, `SIGEV_PULSE_PRIO_INHERIT`, `14r>10r>9r`, `slog2`, atomic `qnx6` WAL) + `7/7` native fault-matrix & stage-latency distributions. |

> **December 11 readiness checks.** See the [QNX rehearsal and physical limits](docs/fault-matrix-report.md#unattended-readiness-check-december-11) and [reproducible Buoy build](firmware/claw-buoy-qnx/README.md). Fresh Buoy observations were available. DHT22 input and lamp delivery remain unverified on this build.
>
> **Earlier physical baseline (December 5)**
> - **Full physical hot-air dry run (`2026-12-05`, [docs/openclaw-live-trace.md](docs/openclaw-live-trace.md)):** Live warm air on the physical **ESP8266EX + DHT22** (`192.168.1.81`, `esp8266.office.1`) drove readings from `23.8°C` → **`30.5°C`** alongside live Downtown Halifax outdoor weather (**`6.3°C`**) → QNX 8.0 `/dev/clawx` (`eval_max_us=37–85 µs`, `0` LLM calls) classified `room_incident` (`warning_2`), alerted the physical **Office Claw Buoy** (`192.168.1.190`), received physical **touchscreen ACK** (`acked: true`, `stale_pulse_drops: 1`), and woke `openclaw/bernie` (`run_id=chatcmpl_55a1ab20-d7ad-4b98-9b92-dc7d0ed7da89`, HTTP 200): Discord `#shoptalk` message `1578855037151477913` + Home Assistant `light.penny_s_lamp` **3x red flash + final ON** (HTTP 200).
> - **Physical hardware baseline:**
>   - **ESP8266EX + DHT22 (`esp8266.office.1`):** Live BearSSL HMAC-SHA256 UDP telemetry (`5 s` cadence) into QNX 8.0 (`192.168.122.158:41234` via host UDP relay), with `30 s` TTL disconnect -> `unavailable` and reconnect recovery verified.
>   - **Office Claw Buoy (`192.168.1.190`, `buoy.office.1`):** Flashed with ESP-IDF 5.4.2 (`firmware/claw-buoy-qnx/`) seamlessly alongside preserved prior-work `esp-openclaw-node` (with automatic gateway-restart reconnect); streams signed AHT20 temperature/humidity telemetry (`15 s` cadence, `buoy.office`) through QNX 8.0 into OpenClaw Bridge SQLite, and verified immediate local `display_alert` (`14 ms` RTT), physical touch ACK + OpenClaw-disconnected ACK, and bounded `display_personality` rendering (`29 ms` RTT) with signed `command_receipt`s.
>   - **Penny's lamp (`light.penny_s_lamp` on `192.168.1.178:8123`):** Driven via OpenClaw/Bernie on QNX escalation (3x red flash + stay on); standalone QNX `ha_local` (`qnx/light/`) remains verified separately with OpenClaw stopped (`claw-nx-pxl.15`, `.16`).
> - **Live OpenClaw Gateway (`bridge/`, `claw-nx-adapter`):** Native OpenClaw plugin (`openclaw.extensions`, `api.pluginConfig`, `api.registerService`, `api.registerTool` -> `AgentToolResult`, offline zero-CDN Control Tower Console & hub docs at `http://0.0.0.0:8787`), 5-hop physical trace, and narrow bounded Dex return path (`personality_accepted=1`, `personality_rejected=2`).
> - **Host suites, cross-builds & fault matrix:** `56/56` host suites (`protocol/v1` `9/9`, `engine` `11/11`, `qnx/ingress` `7/7`, `qnx/buoy` `4/4`, `qnx/light` `3/3`, `qnx/outbox` `4/4`, `qnx/weather_ingress` `5/5`, `bridge` `13/13` with `85.16%` line / `87.20%` function coverage), `12/12` QNX SDP 8.0 `x86_64`/`aarch64le` ELF/object builds (`qcc 12.2.0`, `-Wall -Wextra -Werror`), and `7/7` native QNX fault-matrix scenarios ([docs/fault-matrix-report.md](docs/fault-matrix-report.md)). All QEMU guest timings carry `target_caveat=QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT` and wireless paths carry `wireless_caveat=LOCAL_WIFI_UDP_IS_BEST_EFFORT_NOT_HARD_REAL_TIME`. Final demo video and Devpost submission remain `.9` and `.20`.

---

## System Architecture

Detection, deadlines and Buoy alerts/ACKs stay local under **QNX 8.0**. The standalone light adapter is optional. In the filmed configuration the lamp depends on OpenClaw; the Buoy does not. Slow WAN weather fetches, disk/outbox flushing, and OpenClaw escalations are isolated from the rule path so a stalled fetch or agent outage never moves an indoor evaluation deadline.

```mermaid
flowchart LR
    subgraph LAN["Local LAN (Works Without OpenClaw or WAN)"]
        ESP["ESP8266 + DHT22\n(HMAC-SHA256 UDP)"]
        BUOYS["Claw Buoys (ESP32)\nDisplay + Touch ACK + AHT20"]
        LIGHT["Local Light Actuator\n(Hue Bridge or Local HA)"]
    end

    subgraph QNX["QNX 8.0 RTOS Target — /dev/clawx Daemon (VM / Pi 5)"]
        ING["net_ingress Thread (Prio 10)\nqnx/ingress io-sock UDP"]
        ENG["rule_dispatch Thread (Prio 14)\nPure C99 Engine + CLOCK_MONOTONIC Pulses"]
        BCOORD["local_fanout Thread (Prio 10)\nqnx/buoy Multi-Buoy Fanout + ACK Sync"]
        LADP["qnx/light\n(Bounded Local HTTP)"]
        OUTBOX["qnx/outbox\n(Atomic qnx6 Checkpoint + Outbox)"]
        ING -->|"Bounded Inbox + Pulse"| ENG
        ENG -->|"Bounded LAN queue"| BCOORD
        BUOYS -->|"Signed ACK and receipts"| ING
        ENG -->|"Bounded I/O queue"| IO["io_worker Thread (Prio 9)"]
        IO -->|"Optional actuation"| LADP
        IO -->|"Durable delivery"| OUTBOX
    end

    subgraph WAN["Optional WAN / Reasoning Plane"]
        WX["Ambient Weather Station\n(Downtown Halifax)"]
        WXI["qnx/weather_ingress\n(Low-Prio Bounded Timeout)"]
        BRIDGE["OpenClaw Plugin (bridge/)\nSQLite + Tools + Console"]
        OC["OpenClaw Agent\nQueries + 15s Dex Quip"]
        SVC["Discord + HA Escalations"]
        WX --> WXI
        WXI -.->|"Optional Outdoor Obs"| ING
        OUTBOX -.->|"Snapshot + Events"| BRIDGE
        BRIDGE <--> OC
        BRIDGE --> SVC
    end

    ESP --> ING
    BCOORD -->|"Signed LAN UDP"| BUOYS
    LADP -->|"Direct LAN HTTP"| LIGHT
```

| Layer | Component | Responsibility |
| --- | --- | --- |
| **Local LAN** | `firmware/esp8266/` | Acquires DHT22 room temp/humidity; emits BearSSL HMAC-SHA256 signed `protocol/v1` UDP frames |
| **Local LAN** | `firmware/claw-buoy-qnx/` | ESP-IDF 5.4.2 drop-in LAN QNX listener for [Claw Buoy](https://github.com/DonnieFi/claw-buoy) (`mbedtls` HMAC, touch ACK, applied receipts) |
| **QNX 8.0** | `engine/` + `qnx/probe/` | Deterministic C99 alert state machine + native QNX `ChannelCreate` / `resmgr_attach` / `SIGEV_PULSE_PRIO_INHERIT` / `CLOCK_MONOTONIC` timers |
| **QNX 8.0** | `qnx/ingress/`, `qnx/buoy/`, `qnx/light/` | Isolated `io-sock` workers (`priority 10`, `slog2`) for sensor verification, cross-Buoy ACK fanout, and bounded local light actuation |
| **WAN (Optional)** | `qnx/weather_ingress/` | Separate low-priority stdlib process (`os.nice(10)`, bounded HTTP timeout) for a local Downtown Halifax Ambient Weather station |
| **OpenClaw** | `bridge/` | Zero-dependency OpenClaw plugin (`node:sqlite`), 4 agent tools, Control Tower Console with original SVG Lobster Dex portraits, clean-host installer |

---

## Alert & Classification Flow

QNX evaluates sustained indoor heat deterministically on `CLOCK_MONOTONIC` and compares it with the neighbor weather station **only when the outdoor reading is fresh**. Silence or missing readings always evaluate to `unavailable` or `unknown` — never cooling.

```mermaid
flowchart TD
    OBS["Validated Room Observation\n(ESP8266 DHT22)"] --> FRESH{"Fresh within\nfreshness_ttl_ms?"}
    FRESH -- "No / Silence" --> UNAVAIL["State: UNAVAILABLE\nNotify Buoys (Never Cooling)"]
    FRESH -- "Yes" --> HOT{"Sustained >=\nWarning 1?"}
    HOT -- "No (Cooled <= Recovery)" --> CLEAR["State: NORMAL\nClear Buoys"]
    HOT -- "Yes" --> OUT{"Fresh Outdoor\nReading?"}

    OUT -- "Cooler Outside\n(delta >= margin)" --> ROOM["Label: room_incident"]
    OUT -- "Fresh context\n(delta < 4°C)" --> WEATHER["Label: weather\n(No Room-Fault Label)"]
    OUT -- "Stale or Missing" --> UNK["Label: unknown\n(Indoor Rule Unchanged)"]

    ROOM --> W1["WARNING 1\nImmediate Local Dex Alert\nStart 15s Monotonic ACK Timer"]
    WEATHER --> W1
    UNK --> W1

    W1 --> ACK{"Touch ACK\non Any Buoy?"}
    ACK -- "Yes (Before 15s)" --> SYNC["Cancel ACK Timer\nFan Out sync_ack to All Buoys\n(Monitoring Continues)"]
    ACK -- "No (15s Expires)" --> ESC["WARNING 1 ESCALATED\nOptional local light\nEnqueue Upstream Escalation"]

    SYNC --> W2{"Higher Temp or\nSustained Persist?"}
    ESC --> W2
    W2 -- "Yes" --> CRIT["WARNING 2 (Urgent)\nBuoys + optional local light\n+ Upstream Escalation"]
```

- **Zero tokens on routine operation:** Local rules, cached Dex mascots, and ACK fanout need zero LLM calls. Optional OpenClaw personality generation runs under a strict 15-second deadline (3s in labeled demo mode) and is rejected by QNX if its `event_id`/`revision` is stale.
- **Grounded agent Q&A:** Ask OpenClaw *“What happened in that room?”* — the `bridge/` plugin answers from its SQLite event log with exact indoor/outdoor readings, classification (`room_incident` vs `weather` vs `unknown`), acknowledgment, and recovery evidence.
- **Honest scope:** This is an environmental-alert demonstration, not a certified safety or medical device. Temperature alone does not prove whether an unconnected heater is switched on, and acknowledgment confirms receipt, not safety.

---

## Control Tower Console (`bridge/console/`)

The OpenClaw plugin serves a zero-dependency retro-futurist instrument console (`/` and `/console/*`) directly from [bridge/src/server.mjs](bridge/src/server.mjs):
- **Strict projection (no second rule engine):** Renders authoritative QNX state, indoor/outdoor freshness, `room_incident` vs `weather` vs `unknown` badges, live ACK countdowns, local vs. upstream response receipts, device rack, and chronological event log.
- **Original Lobster Dex portraits ([dex.mjs](bridge/console/dex.mjs)):** Custom inline SVG artwork for every alert state, readable without color or animation (`prefers-reduced-motion` supported).
- **Honest disconnect handling:** Displays `QNX LINK UNKNOWN` and freezes countdowns when QNX stops reporting rather than pretending the target stopped running.

---

## Repository Map

| Path | Description | Status |
| --- | --- | --- |
| [`protocol/v1/`](protocol/v1/) | Versioned `1.0.0` message schema, canonical HMAC-SHA256 validator, `10` signed fixtures, `15` edge-case scenarios | Verified (`9/9` tests) |
| [`engine/`](engine/) | Pure C99 deterministic alert state machine (zero OS/network/disk/LLM deps) | Verified (`11/11` suites) |
| [`bridge/`](bridge/) | OpenClaw plugin (`openclaw.plugin.json`, `node:sqlite`), 4 agent tools, Control Tower Console, clean-host installer, OpenClaw-native Discord/HA escalations & narrow `display_personality` return path | Verified on live OpenClaw + host tests (`11/11`) |
| [`qnx/qemu/`](qnx/qemu/) | Ubuntu 24.04 container hosting QNX SDP 8.0 + x86_64 QEMU Quickstart guest (`./qnx doctor\|install\|boot`) | Verified live (`192.168.122.158`, SSH key + reboot tested) |
| [`qnx/probe/`](qnx/probe/) | Native QNX 8.0 resmgr + `SIGEV_PULSE_PRIO_INHERIT` + `CLOCK_MONOTONIC` timer IPC probe | Verified live on QNX 8.0 (`x86_64`, `aarch64le` built) |
| [`qnx/ingress/`](qnx/ingress/) | C99 `io-sock` UDP sensor ingress (`hmac_sha256`, depth-aware JSON parser, monotonic age translation, `slog2`) | Verified live on QNX 8.0 with physical ESP8266EX + DHT22 (`7/7` host tests) |
| [`qnx/buoy/`](qnx/buoy/) | C99 multi-Buoy local-LAN coordinator (alert fanout, receipt dedupe, cross-Buoy `sync_ack`) | Host-tested (`4/4`) + QNX cross-compiled |
| [`qnx/light/`](qnx/light/) | C99 bounded local-LAN light actuator (Philips Hue Bridge + local HA REST, signed `command_receipt`) | Host-tested (`3/3`) + QNX cross-compiled |
| [`qnx/outbox/`](qnx/outbox/) | C99 packed little-endian atomic CRC-32 lifecycle checkpoint + bounded durable outbox (`qnx6`), obsolete-urgent suppression, permanent-4xx dead-lettering, reconnect `state_snapshot` HTTP flush | Verified live on QNX 8.0 `qnx6` `/data` (`4/4` suites + OS reboot) |
| [`qnx/daemon/`](qnx/daemon/) | Unified QNX 8.0 `/dev/clawx` resmgr IPC rule daemon (`ChannelCreate(_NTO_CHF_UNBLOCK \| _NTO_CHF_DISCONNECT)`, `PTHREAD_PRIO_INHERIT`, priority-separated threads `14r > 10r > 9r`, monotonic timer pulses, CLI/env wiring, `--selftest`) | Verified live on QNX 8.0 (`--selftest`, `pidin`, stalled-worker isolation) |
| [`qnx/weather_ingress/`](qnx/weather_ingress/) | Stdlib Python 3 low-priority Ambient Weather (Downtown Halifax) UDP ingress with bounded HTTP timeouts | Verified live on QNX 8.0 Python 3.14 (`5/5` tests + live `15.5°C` UDP) |
| [`qnx/harness/`](qnx/harness/) | Native QNX 8.0 timing & continuity fault-matrix harness (`run_fault_matrix_qnx.py`) measuring stage latencies (`p50`/`p95`/`p99`/`max`) across 7 fault scenarios | Verified live on QNX 8.0 (`7/7` scenarios passed) |
| [`firmware/esp8266/`](firmware/esp8266/) | ESP8266EX + DHT22 BearSSL HMAC-SHA256 UDP sketch + `secrets.h.example` | Verified live (`192.168.1.78` via `deba:41234` -> QNX `192.168.122.158:41234`, `pxl.4` closed) |
| [`firmware/claw-buoy-qnx/`](firmware/claw-buoy-qnx/) | ESP-IDF 5.4.2 drop-in LAN QNX alert/receipt/ACK/personality bridge for [Claw Buoy](https://github.com/DonnieFi/claw-buoy) | Verified live on physical Office Buoy (`192.168.1.190`, `esp-openclaw-node` preserved) |
| [`docs/`](docs/) | [`architecture.md`](docs/architecture.md), [`openclaw-live-trace.md`](docs/openclaw-live-trace.md), [`storyboard.md`](docs/storyboard.md), [`codelab-qnx-slow-fetch-vs-rule.md`](docs/codelab-qnx-slow-fetch-vs-rule.md), [`qnx-technologies.md`](docs/qnx-technologies.md), [`fault-matrix-report.md`](docs/fault-matrix-report.md), [`qnx-guide.md`](docs/qnx-guide.md), [`qnx-code.md`](docs/qnx-code.md), [`overview.html`](docs/overview.html) | Current |

---

## Running Verification Suites

```bash
# Protocol v1 contracts & fixtures
python3 -m unittest discover -s protocol/v1 -v

# Pure C99 alert state machine (virtual clock)
make -C engine test

# QNX C99 host suites (UDP ingress, 2-Buoy loopback, mock-HTTP light, durable outbox)
make -C qnx/ingress test
make -C qnx/buoy test
make -C qnx/light test
make -C qnx/outbox test

# Low-priority outdoor weather ingress (mock HTTP + live Python -> C99 UDP)
python3 -m unittest discover -s qnx/weather_ingress -v

# OpenClaw plugin, Control Tower Console, escalations/Dex personality & clean-host packaging
npm --prefix bridge test
```

QNX 8.0 target cross-builds (`x86_64` and `aarch64le`) run inside the SDP container (`qnx/qemu/`):
```bash
source /root/qnx800/qnxsdp-env.sh
make -C qnx/probe x86_64 aarch64le
make -C qnx/ingress x86_64 aarch64le
make -C qnx/buoy x86_64 aarch64le
make -C qnx/light x86_64 aarch64le
make -C qnx/outbox x86_64 aarch64le
make -C qnx/daemon x86_64 aarch64le
```

*(Note: `qnx/qemu/var/`, `.env`, `secrets.h`, and `private_buoy_config.h` are gitignored and never committed.)*

---

## QNX Global Hackathon 2026

Built for the [QNX Global Hackathon](https://qnx.devpost.com/) (submission deadline: **December 15, 2026, 2:00 p.m. EST**; planned category: **Robotics & Medical**, without medical or safety certification claims). See [docs/storyboard.md](docs/storyboard.md) for the 2:45 demo plan, prior Claw Buoy vs. new hackathon work breakdown, and verified-vs-planned rubric map. Reference workshop: [Devpost QNX build session with John Hanam](https://www.youtube.com/watch?v=wED19xeEhUg).

Task tracking lives in Beads under epic **`claw-nx-pxl`** (`bd ready` for actionable items; visual board in [docs/overview.html](docs/overview.html)).

Project-owned code is [MIT licensed](LICENSE). Claw Buoy and upstream dependencies retain their own licenses.
