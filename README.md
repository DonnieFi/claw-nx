<div align="center">

# claw-nx

### **Kill the AI. The room still warns you.**
*QNX connects the devices. OpenClaw connects the possibilities.*

[![Stars](https://img.shields.io/github/stars/DonnieFi/claw-nx?style=flat-square&logo=github)](https://github.com/DonnieFi/claw-nx/stargazers)
[![Forks](https://img.shields.io/github/forks/DonnieFi/claw-nx?style=flat-square&logo=github)](https://github.com/DonnieFi/claw-nx/network/members)
[![License](https://img.shields.io/github/license/DonnieFi/claw-nx?style=flat-square)](LICENSE)
[![Hackathon](https://img.shields.io/badge/QNX%20Global%20Hackathon-2026-FF443A?style=flat-square)](https://qnx.devpost.com/)
[![QNX](https://img.shields.io/badge/QNX%20RTOS-8.0-black?style=flat-square)](https://www.qnx.com/)
[![OpenClaw](https://img.shields.io/badge/OpenClaw-Plugin-FF443A?style=flat-square)](https://github.com/openclaw/openclaw)
[![ESP32](https://img.shields.io/badge/ESP32-Claw%20Buoy-0078D4?style=flat-square)](https://github.com/DonnieFi/claw-buoy)
[![Tests](https://img.shields.io/badge/Host%20Suites-59%2F59%20%2B%20Tear%20PBT-2EA043?style=flat-square)](#running-verification-suites)
[![QNX Builds](https://img.shields.io/badge/QNX%20SDP%208.0-12%2F12%20x86__64%20%26%20aarch64le-111111?style=flat-square)](#running-verification-suites)

![claw-nx banner](banner.png)

</div>

---

An office temperature warning should **never** wait on a language model, a cloud round-trip, or a hung gateway.

**QNX 8.0 owns the deterministic plane.** Signed ESP8266 + DHT22 observations hit a native QNX `/dev/clawx` resource manager, evaluate in pure C99 against live local outdoor weather, and fire `CLOCK_MONOTONIC` timer pulses that alert [Claw Buoy](https://github.com/DonnieFi/claw-buoy) touchscreens and accept local touch acknowledgments — **even if the OpenClaw gateway is dead, hung, or offline.**

**OpenClaw owns the agent plane.** When connected, the zero-dependency `claw-nx-adapter` plugin projects QNX's authoritative state into plugin-owned SQLite, serves an offline zero-CDN **Control Tower Console** with original SVG Lobster **Dex** portraits, answers grounded *"What happened in that room?"* queries from real observations, and wakes **`openclaw/bernie`** on unacknowledged or severe escalations to post to Discord `#shoptalk` and flash `light.penny_s_lamp` red 3× (leaving it on). It can **never** veto a local QNX alert or spoof cooling from missing data.

> [!IMPORTANT]
> **Before live deployment**, replace every example secret in your local keyring/firmware and review [docs/readiness-review.md](docs/readiness-review.md). The hardened adapter refuses `liveDelivery: true` with missing keys or tracked fixture secrets.

---

## Measured Proof Scorecard

Every figure below comes directly from executed runs on this repository — never synthetic marketing estimates. All QEMU measurements carry `target_caveat=QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT`; Wi-Fi paths carry `wireless_caveat=LOCAL_WIFI_UDP_IS_BEST_EFFORT_NOT_HARD_REAL_TIME`.

| Proof Dimension | Measured Result | Evidence |
| --- | --- | --- |
| **4+ Hour Continuous Live Soak (QNX 8.0)** | **`3,127`** rule evaluations · **`112 µs`** max eval · **`0`** dropped inbound/outbound frames across ESP8266EX, Office Buoy AHT20, and Downtown Halifax weather | [docs/openclaw-live-trace.md](docs/openclaw-live-trace.md#december-13-live-filming-dry-run--4-hour-continuous-soak) |
| **Gateway-Hung Isolation (QNX 8.0 Rehearsal)** | **`0.827 ms`** QEMU loopback alert **+ ACK** while upstream HTTP is held open (old shared worker missed the `100 ms` budget before separating `local_fanout` `10r` from `io_worker` `9r`) | [scripts/qnx-rehearsal.sh](scripts/qnx-rehearsal.sh) · [docs/fault-matrix-report.md](docs/fault-matrix-report.md#unattended-readiness-check-december-11) |
| **Native QNX 8.0 Fault Matrix** | **`7/7`** scenarios passed (`qnx6` OS reboot recovery, stalled WAN weather, HTTP 503 outage, flood overload, bad-signature rejection, receipt forwarding) | [docs/fault-matrix-report.md](docs/fault-matrix-report.md) |
| **Physical Hardware End-to-End Loop** | Real **ESP8266EX + DHT22**, physical **ESP32 Office Claw Buoy** (`display_alert` / touch ACK / `clear_alert` `stage=applied`), live **Downtown Halifax** weather station, and **`openclaw/bernie`** -> Discord `#shoptalk` + Home Assistant `light.penny_s_lamp` HTTP 200 | [docs/openclaw-live-trace.md](docs/openclaw-live-trace.md) |
| **Automated Verification & Cross-Builds** | **`59/59`** host unit/integration suites (`85.53%` bridge line coverage) + **Tear 0.3.1** property-based suite (`200` cases/property) + **`12/12`** QNX SDP 8.0 `x86_64` & `aarch64le` builds (`-Wall -Wextra -Werror`) | [docs/readiness-review.md](docs/readiness-review.md) |

---

## QNX Global Hackathon 2026 — Judge & Bonus-Prize Quick Links

| Track / Prize | Primary Artifact(s) | What It Proves |
| --- | --- | --- |
| **Main Track: Robotics & Medical** | [docs/storyboard.md](docs/storyboard.md) · [docs/openclaw-live-trace.md](docs/openclaw-live-trace.md) | Real physical hardware (ESP8266EX+DHT22, ESP32 touchscreen Claw Buoy with AHT20, Philips Hue lamp, live Downtown Halifax personal weather station) under deterministic QNX 8.0 supervision — not a pure simulation. Honest non-clinical scope. |
| **Bonus: Best Codelab / Tutorial** | [docs/codelab-qnx-slow-fetch-vs-rule.md](docs/codelab-qnx-slow-fetch-vs-rule.md) | Step-by-step QNX 8.0 tutorial building `/dev/clawx`, `CLOCK_MONOTONIC` timer pulses, `PTHREAD_PRIO_INHERIT`, and an interactive shell sandbox (also served 100% offline at `/codelab.html`). |
| **Bonus: Best Use of QNX-Specific Technologies** | [docs/qnx-technologies.md](docs/qnx-technologies.md) · [docs/fault-matrix-report.md](docs/fault-matrix-report.md) | Line-mapped QNX 8.0 primitives (`ChannelCreate(_NTO_CHF_FIXED_PRIORITY \| _NTO_CHF_UNBLOCK \| _NTO_CHF_DISCONNECT)`, `resmgr_attach`, `SIGEV_PULSE_PRIO_INHERIT`, `14r > 10r > 9r`, `slog2`, atomic `qnx6` WAL) + `7/7` fault matrix. |
| **Readiness Audit & Property Testing** | [docs/readiness-review.md](docs/readiness-review.md) · [tests/tear/review.mjs](tests/tear/review.mjs) | Independent Dec 12 readiness review, Tear 0.3.1 property-based verification (`200` cases/property), reproducible Buoy firmware diffs (`prepare.sh`), and explicit security/timing limits. |

---

## 60-Second Judge Quick Start

Inspect the full system locally on Linux/macOS (Node `>=22.5`, Python 3, `gcc`/`make`), or run the live QNX 8.0 outage rehearsal against a QNX 8.0 Quickstart VM:

```bash
# 1. Run all 59 host suites (protocol, C99 rule engine, QNX C99 host modules, weather, OpenClaw bridge)
python3 -m unittest discover -s protocol/v1 -v && \
make -C engine test && make -C qnx/ingress test && make -C qnx/buoy test && \
make -C qnx/light test && make -C qnx/outbox test && \
python3 -m unittest discover -s qnx/weather_ingress -v && \
npm --prefix bridge test

# 2. Launch the zero-CDN Control Tower Console & 7-tab offline judge hub at http://127.0.0.1:8787/
CLAWX_DB_PATH=/tmp/clawx-demo.sqlite \
CLAWX_KEYRING_PATH=protocol/v1/fixtures/test_keyring.json \
node bridge/src/server.mjs

# 3. Reproduce the QNX 8.0 gateway-hung outage isolation trial on a QNX 8.0 Quickstart VM
scripts/qnx-rehearsal.sh qnxuser@GUEST_IP > report.json
```

---

## System Architecture

Detection, monotonic deadlines, and local Claw Buoy alerts/ACKs stay local under **QNX 8.0**. Only OpenClaw agent `openclaw/bernie` handles external Discord and Home Assistant actions. Slow WAN weather fetches, disk/outbox flushing, and OpenClaw HTTP calls run on lower-priority isolated threads/processes so a stalled fetch or agent outage never moves an indoor evaluation deadline.

```mermaid
flowchart LR
    subgraph LAN["Local LAN (Works Without OpenClaw or WAN)"]
        ESP["ESP8266EX + DHT22\n(BearSSL HMAC-SHA256 UDP)"]
        BUOYS["Claw Buoys (ESP32)\nDisplay + Touch ACK + AHT20"]
    end

    subgraph QNX["QNX 8.0 RTOS Target — /dev/clawx Daemon (VM / Pi 5)"]
        ING["net_ingress Thread (Prio 10r)\nqnx/ingress io-sock UDP"]
        ENG["rule_dispatch Thread (Prio 14r)\nPure C99 Engine + CLOCK_MONOTONIC Pulses"]
        BCOORD["local_fanout Thread (Prio 10r)\nqnx/buoy Multi-Buoy Fanout + ACK Sync"]
        OUTBOX["qnx/outbox\n(Atomic qnx6 Checkpoint + Outbox)"]
        ING -->|"Bounded Inbox[32] + MsgSendPulse"| ENG
        ENG -->|"Bounded LAN Queue[32]"| BCOORD
        BUOYS -->|"Signed ACK & Applied Receipts"| ING
        ENG -->|"Bounded I/O Queue[32]"| IO["io_worker Thread (Prio 9r)"]
        IO -->|"Atomic WAL + HTTP Reconcile"| OUTBOX
    end

    subgraph WAN["Optional WAN / Reasoning Plane"]
        WX["Ambient Weather Station\n(Downtown Halifax)"]
        WXI["qnx/weather_ingress\n(os.nice(10) + Bounded HTTP Timeout)"]
        BRIDGE["OpenClaw Plugin (bridge/)\nSQLite + 4 Tools + Control Tower Console"]
        OC["Bernie (openclaw/bernie)\nGrounded Q&A + 15s Bounded Dex Quip"]
        SVC["Discord #shoptalk + Home Assistant Lamp"]
        WX --> WXI
        WXI -.->|"Optional Outdoor Obs"| ING
        OUTBOX -.->|"Signed Snapshot + Escalation"| BRIDGE
        BRIDGE <--> OC
        OC --> SVC
    end

    ESP --> ING
    BCOORD -->|"Signed LAN UDP"| BUOYS
```

### Why QNX Priority & Thread Isolation Matters (Before vs. After)

During our December 11 rehearsal (`scripts/qnx-rehearsal.sh`), holding the upstream OpenClaw `/ingest` HTTP connection open proved a real bottleneck in an earlier shared-worker layout — and verified the fix directly on QNX 8.0:

| Daemon Design | Upstream HTTP Held Open | Result on QNX 8.0 QEMU Loopback |
| --- | --- | --- |
| **Before:** shared `io_worker` (`9r`) for HTTP + Buoy UDP | Blocked on OpenClaw `/ingest` | Missed the `100 ms` local Buoy alert budget |
| **After:** dedicated `local_fanout` (`10r`) + `_NTO_CHF_FIXED_PRIORITY` on `rule_dispatch` (`14r`) | Blocked on OpenClaw `/ingest` | Local Buoy alert **and** touch ACK completed in **`0.827 ms`** |

| Layer | Component | Responsibility |
| --- | --- | --- |
| **Local LAN** | [`firmware/esp8266/`](firmware/esp8266/) | Acquires DHT22 room temp/humidity; emits BearSSL HMAC-SHA256 signed `protocol/v1` UDP frames (`5 s` cadence) |
| **Local LAN** | [`firmware/claw-buoy-qnx/`](firmware/claw-buoy-qnx/) | Optional ESP-IDF 5.4.2 drop-in LAN QNX overlay for [Claw Buoy](https://github.com/DonnieFi/claw-buoy) (`mbedtls` HMAC, touch ACK, applied receipts, AHT20 telemetry; independent of Buoy's direct OpenClaw WebSocket) |
| **QNX 8.0** | [`engine/`](engine/) + [`qnx/daemon/`](qnx/daemon/) | Deterministic C99 alert state machine + `/dev/clawx` resmgr (`ChannelCreate`, `SIGEV_PULSE_PRIO_INHERIT`, `CLOCK_MONOTONIC` timers, `14r > 10r > 9r`, `slog2`) |
| **QNX 8.0** | [`qnx/ingress/`](qnx/ingress/), [`qnx/buoy/`](qnx/buoy/), [`qnx/outbox/`](qnx/outbox/) | Isolated `io-sock` HMAC verification, cross-Buoy ACK sync, and atomic `qnx6` WAL persistence across OS reboot |
| **WAN (Optional)** | [`qnx/weather_ingress/`](qnx/weather_ingress/) | Separate low-priority stdlib Python process (`os.nice(10)`, bounded HTTP timeout) for live Downtown Halifax Ambient Weather disambiguation |
| **OpenClaw** | [`bridge/`](bridge/) | Zero-dependency OpenClaw plugin (`node:sqlite`), 4 grounded agent tools, offline 7-tab Control Tower Console with original SVG Lobster **Dex** portraits, atomic clean-host installer |

---

## Alert & Classification Flow

QNX evaluates sustained indoor heat deterministically on `CLOCK_MONOTONIC` and compares it against the live Downtown Halifax weather station **only when the outdoor reading is fresh**. Silence or missing readings always evaluate to `unavailable` or `unknown` — **never cooling**.

```mermaid
flowchart TD
    OBS["Validated Room Observation\n(ESP8266EX + DHT22)"] --> FRESH{"Fresh within\nfreshness_ttl_ms?"}
    FRESH -- "No / Silence" --> UNAVAIL["State: UNAVAILABLE\nNotify Buoys (Never Cooling)"]
    FRESH -- "Yes" --> HOT{"Sustained >= Warning 1?"}
    HOT -- "No (Cooled <= Recovery)" --> CLEAR["State: NORMAL\nClear Buoys"]
    HOT -- "Yes" --> OUT{"Fresh Outdoor Reading?"}

    OUT -- "Cooler Outside\n(delta >= margin)" --> ROOM["Label: room_incident"]
    OUT -- "Hot Outside Too\n(delta < 4°C)" --> WEATHER["Label: weather\n(No Room-Fault Label)"]
    OUT -- "Stale or Missing" --> UNK["Label: unknown\n(Indoor Rule Unchanged)"]

    ROOM --> W1["WARNING 1\nImmediate Local Dex Alert\nStart 15s Monotonic ACK Timer"]
    WEATHER --> W1
    UNK --> W1

    W1 --> ACK{"Touch ACK\non Any Buoy?"}
    ACK -- "Yes (Before 15s)" --> SYNC["Cancel ACK Timer\nFan Out sync_ack to All Buoys\n(Monitoring Continues)"]
    ACK -- "No (15s Expires)" --> ESC["WARNING 1 ESCALATED\nEnqueue Upstream Escalation"]

    SYNC --> W2{"Higher Temp or\nSustained Persist?"}
    ESC --> W2
    W2 -- "Yes" --> CRIT["WARNING 2 (Urgent)\nBuoys + Upstream Escalation"]
```

- **Zero tokens on routine operation:** Local rules, cached Dex mascots, and ACK fanout need zero LLM calls. Optional OpenClaw personality generation runs under a strict 15-second deadline (3 s in labeled demo mode) and is rejected by QNX if its `event_id`/`revision` is stale (`personality_accepted=1`, `personality_rejected=2` proven live).
- **Grounded agent Q&A:** Ask OpenClaw *“What happened in that room?”* — `clawx_room_state`, `clawx_event_history`, and `clawx_explain_room` answer from plugin-owned SQLite with exact indoor/outdoor readings, wall-clock age, classification (`room_incident` vs `weather` vs `unknown`), acknowledgment, and recovery evidence.
- **Honest scope:** Environmental-alert demonstration only — not a certified safety or medical device. Temperature alone does not prove whether an unconnected heater is switched on, and touch acknowledgment confirms receipt, not safety.

---

## Live Physical Verification Highlights

- **December 13 Live Filming Dry Run & 4+ Hour Continuous Soak ([docs/openclaw-live-trace.md](docs/openclaw-live-trace.md#december-13-live-filming-dry-run--4-hour-continuous-soak)):**
  - Continuous 4+ hour live run on QNX 8.0 x86_64 QEMU: **`3,127`** rule evaluations (`eval_max_us=112 µs`, `dropped_inbound=0`, `dropped_outbound=0`), streaming real ESP8266EX + DHT22 (`23.6–25.1°C`), physical Office Buoy AHT20 (`25.9–26.8°C`), and live Downtown Halifax weather (`1.6–4.9°C`) into OpenClaw SQLite with continuous `obs_fwd http=200`.
  - Bidirectional QNX <-> physical Office Buoy (`192.168.1.190:41236`) verified with signed `command_receipt`s (`stage=applied` for both `display_alert` and `clear_alert`), alongside direct OpenClaw `device.status` (`ok: true`).
  - Unacknowledged 15 s `CLOCK_MONOTONIC` escalation dry run (labeled signed `28.5°C` frames vs live `4.9°C` outdoor) woke `openclaw/bernie` (`run_id=chatcmpl_6326da52-d9a9-4e58-acaf-bf7f1af3a1f8`, HTTP 200): Discord `#shoptalk` `message_id: 1581768161907314741` + Home Assistant `light.penny_s_lamp` HTTP 200 for all flash + ON commands.
- **December 11–12 Hardening & Readiness Review ([docs/readiness-review.md](docs/readiness-review.md)):**
  - Separated QNX Buoy LAN fanout (`local_fanout` prio `10r`) from disk/HTTP (`io_worker` prio `9r`), verified `0.827 ms` QEMU loopback alert+ACK under blocked HTTP, verified physical Office Buoy touch ACK + `sync_ack` + `clear_alert`, verified state v3 monotonic deadline persistence (`6.04 s` across mid-window daemon restart), and added **Tear 0.3.1** property-based testing (`200` cases/property).
- **December 5 Full Physical Hot-Air Dry Run ([docs/openclaw-live-trace.md](docs/openclaw-live-trace.md#full-physical-hot-air-dry-run-2026-12-05--zero-synthetic-frames)):**
  - Zero synthetic frames: real warm air directly on the physical ESP8266EX + DHT22 (`23.8°C` → **`30.5°C`**) vs live Downtown Halifax weather (**`6.3°C`**) → QNX 8.0 `/dev/clawx` (`eval_max_us=37–85 µs`, `0` LLM calls) classified `room_incident` (`warning_2`), alerted the physical Office Buoy, accepted physical touchscreen ACK (`acked: true`), and triggered `openclaw/bernie` (`Discord 1578855037151477913` + `light.penny_s_lamp` 3× red flash + final ON HTTP 200).

---

## Control Tower Console (`bridge/console/`)

Served 100% offline with zero external CDNs or build step directly from [bridge/src/server.mjs](bridge/src/server.mjs) at `http://127.0.0.1:8787/`:

- **Strict projection (no second rule engine):** Renders authoritative QNX state, indoor/outdoor freshness, `room_incident` vs `weather` vs `unknown` badges, live ACK countdowns, local vs. upstream response receipts, device rack, and chronological event log.
- **Original SVG Lobster Dex portraits ([dex.mjs](bridge/console/dex.mjs)):** Custom inline SVG artwork for every alert state, accessible without color or animation (`prefers-reduced-motion` supported).
- **Built-in 7-tab offline judge hub:** Live Console (`/console/`), Storyboard (`/storyboard.html`), QNX 8.0 Codelab (`/codelab.html`), QNX Technologies (`/qnx-tech.html`), 7-Scenario Fault Matrix (`/fault-matrix.html`), Bead Progress Graph (`/overview.html`), and Readiness Review (`/readiness.html`).
- **Honest disconnect handling:** Displays `QNX LINK UNKNOWN` and freezes countdowns when QNX stops reporting rather than fabricating recovery.

---

## Repository Map

| Path | Description | Verification |
| --- | --- | --- |
| [`protocol/v1/`](protocol/v1/) | Versioned `1.0.0` message schema, canonical HMAC-SHA256 validator, `10` signed fixtures, `15` edge-case scenarios | `9/9` tests |
| [`engine/`](engine/) | Pure C99 deterministic alert state machine (zero OS/network/disk/LLM deps) | `11/11` suites |
| [`bridge/`](bridge/) | Zero-dependency OpenClaw plugin (`openclaw.plugin.json`, `node:sqlite`), 4 agent tools, 7-tab offline Control Tower Console, atomic clean-host installer, Bernie-only live escalation & bounded Dex return path | `16/16` suites (`85.53%` line cov) + Tear PBT |
| [`tests/tear/`](tests/tear/) | Isolated Tear 0.3.1 property-based test harness (`200` cases/property) covering recovery, duplicate ACKs, Bernie routing, history, and retired boots | `7` properties × `200` cases |
| [`qnx/daemon/`](qnx/daemon/) | Unified QNX 8.0 `/dev/clawx` resmgr IPC rule daemon (`14r > 10r > 9r`, `_NTO_CHF_FIXED_PRIORITY`, `PTHREAD_PRIO_INHERIT`, `CLOCK_MONOTONIC` pulses, `--selftest`) | Live QNX 8.0 + `4+ hr` soak (`3,127` evals, `0` drops) |
| [`qnx/ingress/`](qnx/ingress/) | C99 `io-sock` UDP sensor ingress (`hmac_sha256`, depth-aware JSON parser, monotonic age translation, `slog2`) | `7/7` host tests + live ESP8266EX & Buoy |
| [`qnx/buoy/`](qnx/buoy/) | C99 multi-Buoy local-LAN coordinator (alert fanout, receipt dedupe, cross-Buoy `sync_ack`) | `4/4` host tests + physical Office Buoy |
| [`qnx/outbox/`](qnx/outbox/) | C99 packed little-endian atomic CRC-32 checkpoint (v3, reads v2) + bounded durable `qnx6` outbox & reconnect HTTP reconciliation | `4/4` suites + live QNX OS reboot recovery |
| [`qnx/light/`](qnx/light/) | Standalone local-LAN light test fixture outside the daemon (Philips Hue + local HA REST, signed `command_receipt`) | `3/3` host tests + QNX cross-compiled |
| [`qnx/probe/`](qnx/probe/) | Native QNX 8.0 resmgr + `SIGEV_PULSE_PRIO_INHERIT` + `CLOCK_MONOTONIC` timer IPC probe | Live QNX 8.0 (`x86_64`, `aarch64le`) |
| [`qnx/weather_ingress/`](qnx/weather_ingress/) | Stdlib Python 3 low-priority Ambient Weather (Downtown Halifax) UDP ingress (`os.nice(10)`, bounded HTTP timeout) | `5/5` tests + live QNX 8.0 Python 3.14 |
| [`qnx/harness/`](qnx/harness/) | Native QNX 8.0 timing & continuity fault-matrix harness (`run_fault_matrix_qnx.py`) & physical slice gate (`verify_physical_slice.py`) | `7/7` native QNX fault scenarios |
| [`qnx/qemu/`](qnx/qemu/) | Ubuntu 24.04 container hosting QNX SDP 8.0 + x86_64 QEMU Quickstart guest (`./qnx doctor\|install\|boot`) | Live QNX 8.0 guest + reboot tested |
| [`scripts/qnx-rehearsal.sh`](scripts/qnx-rehearsal.sh) | One-command QNX 8.0 gateway-outage isolation rehearsal runner | Verified on QNX 8.0 (`0.827 ms` alert+ACK) |
| [`firmware/esp8266/`](firmware/esp8266/) | ESP8266EX + DHT22 BearSSL HMAC-SHA256 UDP sketch + `secrets.h.example` | Live hardware (`5 s` cadence, `30 s` TTL recovery) |
| [`firmware/claw-buoy-qnx/`](firmware/claw-buoy-qnx/) | ESP-IDF 5.4.2 optional LAN QNX overlay + pinned reproducible patches (`prepare.sh`, `compact.diff`, `lan.diff`) for [Claw Buoy](https://github.com/DonnieFi/claw-buoy) | Live Office Buoy (`display_alert`, touch ACK, AHT20) |
| [`docs/`](docs/) | [`architecture.md`](docs/architecture.md), [`openclaw-live-trace.md`](docs/openclaw-live-trace.md), [`storyboard.md`](docs/storyboard.md), [`codelab-qnx-slow-fetch-vs-rule.md`](docs/codelab-qnx-slow-fetch-vs-rule.md), [`qnx-technologies.md`](docs/qnx-technologies.md), [`fault-matrix-report.md`](docs/fault-matrix-report.md), [`readiness-review.md`](docs/readiness-review.md), [`qnx-guide.md`](docs/qnx-guide.md), [`qnx-code.md`](docs/qnx-code.md), [`overview.html`](docs/overview.html) | Current |

---

## Running Verification Suites

```bash
# Protocol v1 contracts & fixtures (9/9)
python3 -m unittest discover -s protocol/v1 -v

# Pure C99 alert state machine with virtual clock (11/11)
make -C engine test

# QNX C99 host suites: UDP ingress (7/7), 2-Buoy loopback (4/4), light fixture (3/3), durable outbox (4/4)
make -C qnx/ingress test
make -C qnx/buoy test
make -C qnx/light test
make -C qnx/outbox test

# Low-priority outdoor weather ingress: mock HTTP + live Python -> C99 UDP (5/5)
python3 -m unittest discover -s qnx/weather_ingress -v

# OpenClaw plugin, Control Tower Console, Bernie routing & clean-host installer (16/16)
npm --prefix bridge test

# Isolated Tear 0.3.1 property-based test suite (200 cases/property)
npm --prefix tests/tear ci --ignore-scripts --omit=optional
npm --prefix tests/tear test
```

QNX 8.0 target cross-builds (`x86_64` and `aarch64le`, `12/12` targets, `qcc 12.2.0`, `-Wall -Wextra -Werror`) run inside the SDP container (`qnx/qemu/`):
```bash
source /root/qnx800/qnxsdp-env.sh
make -C qnx/probe x86_64 aarch64le
make -C qnx/ingress x86_64 aarch64le
make -C qnx/buoy x86_64 aarch64le
make -C qnx/light x86_64 aarch64le
make -C qnx/outbox x86_64 aarch64le
make -C qnx/daemon x86_64 aarch64le
```

*(Note: `qnx/qemu/var/`, `.env`, `.openclaw/`, `secrets.h`, and `private_buoy_config.h` are gitignored and never committed.)*

---

## QNX Global Hackathon 2026

Built for the [QNX Global Hackathon](https://qnx.devpost.com/) (submission deadline: **December 15, 2026, 2:00 p.m. EST**; category: **Robotics & Medical**, without medical or life-safety certification claims). See [docs/storyboard.md](docs/storyboard.md) for the 2:45 demo storyboard, prior Claw Buoy vs. new hackathon work provenance, and judging rubric evidence map. Reference workshop: [Devpost QNX build session with John Hanam](https://www.youtube.com/watch?v=wED19xeEhUg).

Task tracking lives in Beads under epic **`claw-nx-pxl`** (`bd ready` for actionable items; visual board in [docs/overview.html](docs/overview.html)).

Project-owned code is [MIT licensed](LICENSE). Claw Buoy and upstream dependencies retain their own licenses.
