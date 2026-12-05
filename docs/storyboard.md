# claw-nx — Product Story, Under-3-Minute Storyboard & Judging Evidence Map

**Target event:** QNX Global Hackathon 2026 (submission deadline: **December 15, 2026, 2 p.m. EST**; rules: <https://qnx.devpost.com/rules>).
**Planned category:** **Robotics & Medical** — emphasizing deterministic local coordination, monotonic deadlines, and fault-isolated operation without making any medical or life-safety certification claims. The indoor-versus-outdoor heat comparison is demo context for Robotics & Medical, not a low-level driver entry.

---

## 1. Product Narrative & Resolved Scope

### Why QNX + OpenClaw
**QNX connects the devices. OpenClaw connects the possibilities.**

Smart-home agents usually collapse sensor polling, alert timing, and language reasoning into one cloud- or LLM-dependent path. `claw-nx` draws a hard architectural boundary:

- **QNX 8.0 RTOS** owns local device coordination, bounded IPC ingress, deterministic rule evaluation, one-shot `CLOCK_MONOTONIC` deadlines, cross-room Buoy acknowledgment fanout, and a bounded durable outbox. Rule evaluation never blocks on network, disk, logging, or LLM calls, and QNX never calls Home Assistant directly in the unified flow.
- **OpenClaw** owns conversation, grounded room-history explanations, optional bounded personality generation (15s real / 3s labeled demo deadline), and downstream service integrations (`openclaw/bernie` driving Discord `#shoptalk` and Home Assistant `light.penny_s_lamp` `turn_on`/`turn_off` when deterministically triggered by QNX's signed `escalate_upstream` / recovery snapshot).

### User Benefit
A room overheating should not wait on cloud round-trips or LLM tokens to warn the household, nor should a hot summer afternoon trigger false room-fault alarms. QNX delivers immediate local visual warnings to Claw Buoys and a local light actuator within a measured local budget (not unproven "zero-latency" claims), classifies indoor heat against an optional neighbor weather station (`RobieandNorth`, accessed with permission), and hands OpenClaw a deduplicated, grounded event record so *"What happened in that room?"* is answered from real observations.

### Resolved Hackathon Scope
- **Runtime:** QNX 8.0 RTOS (existing hackathon license; no DDS/RTPS required).
- **Physical demo baseline:** ESP8266EX + DHT22 room sensor (`192.168.1.78`), assembled Office Claw Buoy (ESP32 + AHT20 + touch screen, `192.168.1.190`), Penny's lamp (`light.penny_s_lamp` via local Home Assistant at `192.168.1.178:8123`), and the neighbor Ambient Weather station `RobieandNorth` (keys only in gitignored `.env`).
- **Narration:** Donnie's voice. No text-to-speech.
- **Spoken order (unified QNX + OpenClaw flow):** Donnie at the computer, the Office Buoy lights first from QNX (`CLOCK_MONOTONIC`, zero LLM). When unacknowledged past the `15 s` deadline, QNX deterministically sends `escalate_upstream` to OpenClaw (`openclaw/bernie`), which posts to Discord `#shoptalk` and flashes Penny's lamp (`light.penny_s_lamp`, `effect: "breathe"`), then turns the lamp off when the room cools. He also stops `openclaw-gateway.service` to show QNX + the Office Buoy still alerting and acknowledging locally with no LLM, while QNX's `qnx6` outbox buffers upstream state until OpenClaw returns. (Verified live `2026-11-29` in [openclaw-live-trace.md](openclaw-live-trace.md): Discord `1576751192690663495` + HA `turn_on`/`turn_off` HTTP 200.)
- **Explicit exclusions:** No camera processing in the demo (`camera_metadata` is a schema-only extension example). No safety/medical certification claims: temperature does not prove an unconnected heater is switched on, and touch acknowledgment confirms receipt, not safety.
- **Optional bonus side quests (non-blocking):** `claw-nx-pxl.22` (QNX 8 codelab) and `claw-nx-pxl.23` (Best Use of QNX-specific Technologies).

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

**Live outdoor reading at this revision (2026-11-23T22:34:00Z):** `RobieandNorth` `12.6°C`, `92%` RH, station clock `2026-11-23T22:34:00.000Z`. The 2026-11-22 physical slice ran with OpenClaw stopped and no WAN, so it did not capture a same-moment outdoor sample. The earlier verified QNX live sample is `15.5°C` (`claw-nx-pxl.21`, 2026-11-21). Speak the fresh wall-clock station reading on film day. Do not speak `12.6°C` or `15.5°C` as if it were that moment unless the station read is repeated on camera.

**Ambient indoor on the physical slice:** ESP8266EX + DHT22 `seq=15`, `23.5°C`, `45.3%` RH (`2026-11-22`). The Buoy and lamp cycles used labeled signed `28.5°C` threshold-crossing frames on the same `esp8266.office.1` identity. Those frames are not the ambient sensor reading.

**Not the spoken demo** (fault-matrix evidence only, [docs/fault-matrix-report.md](fault-matrix-report.md)): mock `/ingest` HTTP 503, the local UDP Buoy stand-in, and the hung weather socket. A both-hot `weather` label and a missing-outdoor `unknown` label stay off camera unless that day's live station actually produces them.

| Time | Beat | Visual / On-Screen Action | What It Proves |
| --- | --- | --- | --- |
| `0:00–0:20` | **1. Hook** | Donnie at the computer. Desk: ESP8266EX + DHT22, Office Buoy, Penny's lamp. On screen: QNX local path vs OpenClaw path. | Ownership split. Narration is Donnie's voice. |
| `0:20–0:50` | **2. Buoy lights first** | Show the fresh `RobieandNorth` reading beside the office sensor. A labeled threshold-crossing frame makes QNX classify `room_incident` and light the Office Buoy immediately. Donnie taps the Buoy. No LLM call on this path. | Local decision and touch ack before any cloud or model step. Buoy is first. |
| `0:50–1:25` | **3. Gateway down (local survival) -> Gateway up (QNX triggers Bernie)** | Donnie stops `openclaw-gateway.service`: QNX + Office Buoy still alert and acknowledge locally with zero LLM, while `qnx6` outbox queues upstream state. When `openclaw-gateway.service` is up and an alert goes unacknowledged past QNX's `15 s` `CLOCK_MONOTONIC` deadline, QNX sends `escalate_upstream` to OpenClaw, waking `openclaw/bernie` to ping Discord `#shoptalk` and breathe Penny's lamp (and turn it off on recovery). | Unified boundary: QNX owns deterministic local survival & escalation decision; OpenClaw owns downstream Discord/HA services. |
| `1:25–1:55` | **4. Gateway back, grounded answer** | With the gateway up, Donnie asks what the office sensor last reported. `clawx_room_state` answers from the plugin SQLite row with wall-clock age. | OpenClaw reads QNX evidence. It does not own the local deadline. |
| `1:55–2:20` | **5. Bounded Dex, separate from the outage** | Optional: one bounded Dex line returns OpenClaw → QNX → Office Buoy inside the 15 s deadline. A stale revision or expired line is rejected on QNX and does not reach the Buoy. | Late personality cannot overwrite the local alert. Not part of the gateway-down shot. |
| `2:20–2:45` | **6. Measured evidence** | Stage table from the fault-matrix report: detection, Buoy fanout, ack, lamp, each with its own budget. Name the QEMU scheduling caveat and the Wi-Fi caveat. Discord delivery stays off this shot. | Timing claims match the report. `claw-nx-pxl.8` live Discord/HA send is a later gateway-up run. |

---

## 4. Judging Rubric → Observable Evidence Checklist

*Status column explicitly distinguishes **Verified now** from **Planned (bead tracked)** so no unbuilt work is overstated.*

| Rubric Criterion | Engineering Claim | Observable Artifact(s) | Current Status |
| --- | --- | --- | --- |
| **Implementation (QNX RTOS & Quality)** | Native QNX 8.0 target bring-up, bounded C99 rule engine, QNX IPC (`ChannelCreate`/`MsgSendPulse`/`CLOCK_MONOTONIC` timers), priority separation, durable outbox. | - `engine/` C99 pure state machine + 11 virtual-clock suites (`claw-nx-pxl.6`)<br>- `protocol/v1/` schema + fixtures (`claw-nx-pxl.3`)<br>- QNX 8.0 QEMU guest `192.168.122.158` (`claw-nx-pxl.2`)<br>- QNX IPC rule daemon + priority isolation (`claw-nx-pxl.13`)<br>- Durable outbox & restart reconciliation (`claw-nx-pxl.14`) | **Verified now** on the QEMU guest. Pi 5 numbers are not these numbers. |
| **Design (Boundaries, Contracts & UI)** | Strict local-vs-WAN separation, authenticated bounded messages (`<= 2048 B`), no second rule engine in UI, accessible status without color/animation. | - [docs/architecture.md](architecture.md)<br>- `protocol/v1/schema.json` & `validator.py` (HMAC-SHA256, `local_lan` vs `wan`)<br>- `bridge/` plugin-owned SQLite adapter (`claw-nx-pxl.7`)<br>- `bridge/console/` Control Tower Console + original SVG Dex (`claw-nx-pxl.11`) | **Verified now** (all unit/integration tests passing) |
| **Impact (User Value & Reusability)** | Brings unsupported microcontrollers into OpenClaw safely; eliminates false room-fault escalations during heatwaves; reusable plugin contract. | - Grounded room query (`bridge/src/tools.mjs`, live trace in [openclaw-live-trace.md](openclaw-live-trace.md))<br>- Reusable plugin package (`claw-nx-pxl.17`)<br>- Physical ESP8266EX + Office Buoy + Penny's lamp slice (`claw-nx-pxl.4`, `.5`, `.15`, `.16`) | **Verified now** on the named devices. The 2026-11-22 slice ran with OpenClaw stopped. |
| **Innovation (Deterministic + Agentic Hybrid)** | Deterministic QNX real-time authority paired with bounded, revision-gated OpenClaw reasoning and outdoor-context disambiguation. | - Revision/expiry-gated personality rejection, including one accepted and two rejected Buoy lines ([openclaw-live-trace.md](openclaw-live-trace.md))<br>- Fault matrix with physical Buoy and lamp stages (`claw-nx-pxl.18`, [fault-matrix-report.md](fault-matrix-report.md))<br>- Live Discord/HA connector check (`claw-nx-pxl.8`): curl to `openclaw/bernie`, Discord `1574560981177204747`, lamp breathe HTTP 200<br>- Final video and Devpost entry (`claw-nx-pxl.9`, `.20`) | Personality return path, fault matrix, and the 2026-11-23 Discord/HA connector check: **recorded**. Video and Devpost: **not done**. |
