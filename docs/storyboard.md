# claw-nx — Product Story, Under-3-Minute Storyboard & Judging Evidence Map

**Target event:** QNX Global Hackathon 2026 (submission deadline: **December 15, 2026, 2 p.m. EST**; rules: <https://qnx.devpost.com/rules>).
**Planned category:** **Robotics & Medical** — emphasizing deterministic local coordination, monotonic deadlines, and fault-isolated operation without making any medical or life-safety certification claims. The indoor-versus-outdoor heat comparison is demo context for Robotics & Medical, not a low-level driver entry.

---

## 1. Product Narrative & Resolved Scope

### Why QNX + OpenClaw
**Kill the AI. The room still warns you.**
*QNX connects the devices. OpenClaw connects the possibilities.*

Smart-home and edge-AI systems usually collapse sensor polling, alert timing, and language reasoning into one cloud- or LLM-dependent path. `claw-nx` draws a hard architectural boundary (demonstrating deterministic edge supervision with bounded AI assistance for Robotics, facility, and non-clinical environmental monitoring):

- **QNX 8.0 RTOS** owns local device coordination, bounded IPC ingress (`/dev/clawx`), deterministic rule evaluation, one-shot `CLOCK_MONOTONIC` deadlines, cross-room Buoy acknowledgment fanout, and a bounded durable `qnx6` outbox. Rule evaluation never blocks on network, disk, logging, or LLM calls, and QNX never calls Home Assistant directly in the unified flow.
- **OpenClaw** owns conversation, grounded room-history explanations, optional bounded personality generation (15s real / 3s labeled demo deadline), and downstream service integrations (`openclaw/bernie` driving Discord `#shoptalk` and flashing Home Assistant `light.penny_s_lamp` red 3x, leaving it on, when deterministically triggered by QNX's signed `escalate_upstream`).

### User Benefit
A room overheating should not wait on cloud round-trips or LLM tokens to warn the household, nor should a hot summer afternoon trigger false room-fault alarms. QNX delivers immediate local visual warnings to Claw Buoys and a local light actuator within a measured local budget (not unproven "zero-latency" claims), classifies indoor heat against a live local weather station in Downtown Halifax, and hands OpenClaw a deduplicated, grounded event record so *"What happened in that room?"* is answered from real observations.

### Resolved Hackathon Scope
- **Runtime:** QNX 8.0 RTOS (existing hackathon license; no DDS/RTPS required).
- **Physical demo baseline:** ESP8266EX + DHT22 room sensor (real warm air / hot breath trigger, `esp8266.office.1`), assembled Office Claw Buoy (ESP32 + AHT20 + touch screen, `192.168.1.190`), Penny's lamp (`light.penny_s_lamp` via local Home Assistant at `192.168.1.178:8123`), and a live Ambient Weather personal weather station in Downtown Halifax (keys only in gitignored `.env`).
- **Narration:** Donnie's voice. No text-to-speech.
- **Spoken order (unified QNX + OpenClaw flow):** Donnie opens with *"Kill the AI. The room still warns you."* Real warm air hits the physical ESP8266EX + DHT22; QNX classifies `room_incident` against live Downtown Halifax weather and lights the Office Buoy first (`CLOCK_MONOTONIC`, zero LLM). Donnie taps the Buoy to ACK. He stops `openclaw-gateway.service` to show QNX + Office Buoy still alerting and acknowledging locally with no LLM while QNX's `qnx6` outbox buffers upstream state. With `openclaw-gateway.service` up, an unacknowledged alert or `WARNING_2` triggers QNX's signed `escalate_upstream` to OpenClaw (`openclaw/bernie`), which posts to Discord `#shoptalk` and flashes Penny's lamp (`light.penny_s_lamp`) red 3 times (leaving it on). (Verified live `2026-12-05` with zero synthetic frames in [openclaw-live-trace.md](openclaw-live-trace.md): `30.5°C` vs `6.3°C`, touch ACK, Discord `1578855037151477913`, HA 3x red flash + final ON HTTP 200.)
- **Explicit exclusions:** No camera processing in the demo (`camera_metadata` is a schema-only extension example). No safety/medical certification claims: temperature does not prove an unconnected heater is switched on, and touch acknowledgment confirms receipt, not safety.
- **Bonus prizes targeted ($3,500 each):** `claw-nx-pxl.22` (Best Codelab / Tutorial: [codelab-qnx-slow-fetch-vs-rule.md](codelab-qnx-slow-fetch-vs-rule.md)) and `claw-nx-pxl.23` (Best Use of QNX-Specific Technologies: [qnx-technologies.md](qnx-technologies.md)).

---

## 2. Prior Work vs. New Hackathon Work

| Area | Provenance | Details |
| --- | --- | --- |
| **Claw Buoy base prototype** | **Prior work** ([DonnieFi/claw-buoy](https://github.com/DonnieFi/claw-buoy)) | Assembled ESP32 touchscreen companion with existing OpenClaw connection and base hardware enclosure. |
| **QNX 8.0 orchestration & IPC layer** | **New hackathon work** | Protocol v1 contracts (`protocol/v1/`), pure C99 rule engine (`engine/`), QNX IPC/pulse/timer service (`claw-nx-pxl.13`), durable outbox (`claw-nx-pxl.14`). |
| **Direct local Buoy & device ingress** | **New hackathon work** | Authenticated local QNX → Buoy alert/ack listener (`claw-nx-pxl.5`), ESP8266EX DHT22 ingress (`claw-nx-pxl.4`), direct local light actuator (`claw-nx-pxl.15`), low-priority outdoor weather ingress (`claw-nx-pxl.21`). |
| **OpenClaw adapter & Control Tower Console** | **New hackathon work** | Plugin-owned SQLite adapter & grounded query tools (`bridge/`), companion Control Tower Console with original SVG Lobster Dex assets (`bridge/console/`), reusable extension package (`claw-nx-pxl.17`). |
| **Timing & continuity evidence** | **New hackathon work** | Measured stage budgets, upstream-disconnect continuity, and load/fault matrix (`claw-nx-pxl.18`). |

---

## 3. Under-3-Minute Demo Storyboard (`2:45` target)

*Disclosure rule: any simulated sensor input, accelerated countdown, or VM-only trace shown on screen must carry a clear on-screen label. QEMU timings carry `target_caveat=QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT`. Wi-Fi paths carry `wireless_caveat=LOCAL_WIFI_UDP_IS_BEST_EFFORT_NOT_HARD_REAL_TIME`.*

**Live outdoor reading at this revision (2026-11-23T22:34:00Z):** Downtown Halifax `12.6°C`, `92%` RH, station clock `2026-11-23T22:34:00.000Z`. The 2026-11-22 physical slice ran with OpenClaw stopped and no WAN, so it did not capture a same-moment outdoor sample. The earlier verified QNX live sample is `15.5°C` (`claw-nx-pxl.21`, 2026-11-21). Speak the fresh wall-clock station reading on film day. Do not speak `12.6°C` or `15.5°C` as if it were that moment unless the station read is repeated on camera.

**Ambient indoor on the physical slice:** ESP8266EX + DHT22 `seq=15`, `23.5°C`, `45.3%` RH (`2026-11-22`). The Buoy and lamp cycles used labeled signed `28.5°C` threshold-crossing frames on the same `esp8266.office.1` identity. Those frames are not the ambient sensor reading.

**Not the spoken demo** (fault-matrix evidence only, [docs/fault-matrix-report.md](fault-matrix-report.md)): mock `/ingest` HTTP 503, the local UDP Buoy stand-in, and the hung weather socket. A both-hot `weather` label and a missing-outdoor `unknown` label stay off camera unless that day's live station actually produces them.

| Time | Beat | Visual / On-Screen Action | What It Proves |
| --- | --- | --- | --- |
| `0:00–0:20` | **1. Hook** | *"Kill the AI. The room still warns you."* Desk: ESP8266EX + DHT22, Office Buoy, Penny's lamp. On screen: redesigned Control Tower Console showing QNX 8.0 Deterministic Plane vs OpenClaw Agent Plane. | Ownership split + real physical hardware (not simulation). Narration is Donnie's voice. |
| `0:20–0:50` | **2. Live weather comparison & Buoy lights first (real warm air)** | Point to the fresh Downtown Halifax personal weather station reading (e.g. `~6°C`) beside the office ESP8266EX + DHT22 on the Control Tower Console. Donnie blows warm air onto the DHT22: QNX compares indoor vs. outdoor (`ΔT >= 3°C`), classifies **`room_incident`** (not a hot-weather day, and never letting a stale/stalled weather fetch suppress or fake cooling), and lights the Office Buoy immediately. Donnie taps the Buoy to ACK (`stale_pulse_drops: 1`). Zero LLM calls on this path. | Real physical trigger, weather-station disambiguation (`room_incident` vs `weather` vs `unknown`), local decision, and touch ACK before any cloud or model step. |
| `0:50–1:25` | **3. Gateway down (local survival) -> Gateway up (QNX triggers Bernie)** | Donnie stops `openclaw-gateway.service`: QNX + Office Buoy still alert and acknowledge locally with zero LLM while `qnx6` outbox buffers upstream state. With `openclaw-gateway.service` up, an unacknowledged alert or `WARNING_2` triggers QNX `escalate_upstream`, waking `openclaw/bernie` to ping Discord `#shoptalk` and flash Penny's lamp (`light.penny_s_lamp`) red 3 times (leaving it on). | Unified boundary: QNX owns deterministic local survival & escalation decision; OpenClaw owns downstream Discord/HA services. |
| `1:25–1:55` | **4. Gateway back, grounded answer** | With the gateway up, Donnie asks what the office sensor last reported. `clawx_room_state` answers from the plugin SQLite row with wall-clock age. | OpenClaw reads QNX evidence. It does not own the local deadline. |
| `1:55–2:20` | **5. Bounded Dex, separate from the outage** | Optional: one bounded Dex line returns OpenClaw → QNX → Office Buoy inside the 15 s deadline. A stale revision or expired line is rejected on QNX and does not reach the Buoy. | Late personality cannot overwrite the local alert. Not part of the gateway-down shot. |
| `2:20–2:45` | **6. Measured QNX proof** | Flash `pidin -p clawx_daemon_x86_64` (`14r > 10r > 9r`), `cat /dev/clawx`, and the stage table from [fault-matrix-report.md](fault-matrix-report.md). Name the QEMU scheduling caveat and Wi-Fi caveat. | Genuine QNX 8.0 engineering + honest measured stage budgets. |

---

## 4. Judging Rubric → Observable Evidence Checklist

*Status column explicitly distinguishes **Verified now** from **Remaining (bead tracked)** so no unbuilt work is overstated.*

| Rubric Criterion / Prize | Engineering Claim | Observable Artifact(s) | Current Status |
| --- | --- | --- | --- |
| **Implementation (QNX RTOS & Quality)** | Native QNX 8.0 target bring-up, bounded C99 rule engine, QNX IPC (`ChannelCreate(_NTO_CHF_FIXED_PRIORITY)`/`MsgSendPulse`/`CLOCK_MONOTONIC` timers), priority separation (`14r > 10r > 9r`), dedicated `local_fanout` thread, durable `qnx6` outbox, `12/12` `x86_64`/`aarch64le` QNX SDP 8.0 builds. | - `engine/` C99 pure state machine (`11/11` virtual-clock suites)<br>- `protocol/v1/` schema + fixtures (`9/9`)<br>- QNX 8.0 QEMU guest `192.168.122.158` (`claw-nx-pxl.2`)<br>- QNX IPC rule daemon + priority isolation (`claw-nx-pxl.13`, `0.827 ms` alert+ACK under blocked HTTP via `scripts/qnx-rehearsal.sh`)<br>- Durable `qnx6` outbox & OS reboot recovery (`claw-nx-pxl.14`) | **Verified now** on QEMU guest (`12/12` SDP 8.0 builds, `59/59` host suites + Tear 0.3.1 PBT, `3,127`-eval 4+ hr continuous live soak with `0` drops). Pi 5 numbers are not these numbers. |
| **Design (Boundaries, Contracts & UI)** | Strict local-vs-WAN separation, authenticated bounded messages (`<= 2048 B`), Bernie-only live escalation routing, zero-CDN offline Control Tower Console & 7-tab hub docs (no second rule engine), accessible status without color/animation. | - [docs/architecture.md](architecture.md) & [docs/readiness-review.md](readiness-review.md)<br>- `protocol/v1/schema.json` & `validator.py` (HMAC-SHA256, `local_lan` vs `wan`)<br>- `bridge/` plugin-owned SQLite adapter (`16/16` tests, `85.53%` line coverage) + `tests/tear/` (`200` cases/property)<br>- `bridge/console/` plane-separated Control Tower Console + original SVG Dex | **Verified now** (all host tests, Tear PBT & offline zero-CDN checks passing) |
| **Impact (User Value & Reusability)** | Brings unsupported microcontrollers into OpenClaw safely; eliminates false room-fault escalations during heatwaves; reusable plugin contract for edge supervision. | - Grounded room query (`bridge/src/tools.mjs`, live traces in [openclaw-live-trace.md](openclaw-live-trace.md))<br>- Reusable plugin package (`claw-nx-pxl.17`)<br>- Physical ESP8266EX + Office Buoy + Penny's lamp dry runs (`2026-12-05` zero-synthetic hot air & `2026-12-13` unacknowledged escalation + 4+ hr soak) | **Verified now** on physical hardware (`30.5°C` vs `6.3°C`, Buoy touch ACK & `stage=applied` receipts, Discord `1578855037151477913` / `1581768161907314741`, HA HTTP 200). |
| **Innovation & AI Creativity** | Deterministic QNX real-time authority paired with bounded, revision-gated OpenClaw reasoning and outdoor-context disambiguation. | - Revision/expiry-gated personality rejection (`personality_accepted=1`, `personality_rejected=2`, [openclaw-live-trace.md](openclaw-live-trace.md))<br>- `7/7` native fault matrix ([fault-matrix-report.md](fault-matrix-report.md)) & Dec 12 readiness review ([readiness-review.md](readiness-review.md))<br>- Full physical hot-air & unacknowledged escalation dry runs (`2026-12-05`, `2026-12-13`)<br>- Final video and Devpost entry (`claw-nx-pxl.9`, `.20`) | Physical dry runs, 4+ hr soak, personality return path, Tear PBT, and fault matrix: **verified & recorded**. Final video & Devpost: **next**. |
| **Bonus: Best Codelab / Tutorial ($3,500)** | Reproducible QNX 8.0 step-by-step codelab with interactive `/dev/clawx` sandbox & real QNX outputs. | - [docs/codelab-qnx-slow-fetch-vs-rule.md](codelab-qnx-slow-fetch-vs-rule.md) (also served 100% offline at `/codelab.html`) | **Verified now** (line anchors & outputs verified against current code). |
| **Bonus: Best Use of QNX-Specific Technologies ($3,500)** | Deep, justified use of native QNX 8.0 primitives mapped line-by-line to code and live `pidin`/`slog2info` traces. | - [docs/qnx-technologies.md](qnx-technologies.md) & [docs/fault-matrix-report.md](fault-matrix-report.md) | **Verified now** (all code line anchors & traces synced). |
