# claw-nx — Product Story, Under-3-Minute Storyboard & Judging Evidence Map

**Target event:** QNX Global Hackathon 2026 (submission deadline: **December 15, 2026, 2 p.m. EST**; rules: <https://qnx.devpost.com/rules>).
**Planned category:** **Robotics & Medical** — emphasizing deterministic local coordination, monotonic deadlines, and fault-isolated operation without making any medical or life-safety certification claims. The indoor-versus-outdoor heat comparison is demo context for Robotics & Medical, not a low-level driver entry.

---

## 1. Product Narrative & Resolved Scope

### Why QNX + OpenClaw
**QNX connects the devices. OpenClaw connects the possibilities.**

Smart-home agents usually collapse sensor polling, alert timing, and language reasoning into one cloud- or LLM-dependent path. `claw-nx` draws a hard architectural boundary:

- **QNX 8.0 RTOS** owns local device coordination, bounded IPC ingress, deterministic rule evaluation, one-shot `CLOCK_MONOTONIC` deadlines, cross-room Buoy acknowledgment fanout, local actuator control, and a bounded durable outbox. Rule evaluation never blocks on network, disk, logging, or LLM calls.
- **OpenClaw** owns conversation, grounded room-history explanations, optional bounded personality generation (15s real / 3s labeled demo deadline), and WAN service integrations (Discord, Home Assistant lights).

### User Benefit
A room overheating should not wait on cloud round-trips or LLM tokens to warn the household, nor should a hot summer afternoon trigger false room-fault alarms. QNX delivers immediate local visual warnings to Claw Buoys and a local light actuator within a measured local budget (not unproven "zero-latency" claims), classifies indoor heat against an optional neighbor weather station (`RobieandNorth`, accessed with permission), and hands OpenClaw a deduplicated, grounded event record so *"What happened in that room?"* is answered from real observations.

### Resolved Hackathon Scope
- **Runtime:** QNX 8.0 RTOS (existing hackathon license; no DDS/RTPS required).
- **Physical demo baseline:** ESP8266 + DHT11 room sensor, assembled Office Claw Buoy (ESP32 + AHT20 + touch screen), one local light actuator, optional neighbor Ambient Weather station (`RobieandNorth` via `WEATHER_APP_KEY` / `WEATHER_STATION_KEY` in gitignored `.env`).
- **Explicit exclusions:** No camera processing in the demo (`camera_metadata` is a schema-only extension example). No safety/medical certification claims: temperature does not prove an unconnected heater is switched on, and touch acknowledgment confirms receipt, not safety.
- **Optional bonus side quests (non-blocking):** `claw-nx-pxl.22` (QNX 8 codelab) and `claw-nx-pxl.23` (Best Use of QNX-specific Technologies).

---

## 2. Prior Work vs. New Hackathon Work

| Area | Provenance | Details |
| --- | --- | --- |
| **Claw Buoy base prototype** | **Prior work** ([DonnieFi/claw-buoy](https://github.com/DonnieFi/claw-buoy)) | Assembled ESP32 touchscreen companion with existing OpenClaw connection and base hardware enclosure. |
| **QNX 8.0 orchestration & IPC layer** | **New hackathon work** | Protocol v1 contracts (`protocol/v1/`), pure C99 rule engine (`engine/`), QNX IPC/pulse/timer service (`claw-nx-pxl.13`), durable outbox (`claw-nx-pxl.14`). |
| **Direct local Buoy & device ingress** | **New hackathon work** | Authenticated local QNX → Buoy alert/ack listener (`claw-nx-pxl.5`), ESP8266 DHT11 ingress (`claw-nx-pxl.4`), direct local light actuator (`claw-nx-pxl.15`), low-priority outdoor weather ingress (`claw-nx-pxl.21`). |
| **OpenClaw adapter & Control Tower Console** | **New hackathon work** | Plugin-owned SQLite adapter & grounded query tools (`bridge/`), companion Control Tower Console with original SVG Lobster Dex assets (`bridge/console/`), reusable extension package (`claw-nx-pxl.17`). |
| **Timing & continuity evidence** | **New hackathon work** | Measured stage budgets, upstream-disconnect continuity, and load/fault matrix (`claw-nx-pxl.18`). |

---

## 3. Under-3-Minute Demo Storyboard (`2:45` target)

*Disclosure rule: any simulated sensor input, accelerated countdown, or VM-only trace shown on screen must carry a clear on-screen label.*

| Time | Beat | Visual / On-Screen Action | What It Proves |
| --- | --- | --- | --- |
| `0:00–0:20` | **1. Hook & Boundary** | Split view: desk hardware (ESP8266/DHT11, Office Buoy, light actuator) + QNX 8 architecture diagram (`Two paths, one event`). | Clear ownership split: QNX local RTOS path vs. OpenClaw WAN/reasoning path. |
| `0:20–0:55` | **2. Room-Incident Case + Touch Ack** | Room temp exceeds Warning 1 threshold while fresh neighbor outdoor reading (`RobieandNorth`) is cooler. QNX classifies `room_incident`, drives Buoy Warning 1 immediately, starts 15s `CLOCK_MONOTONIC` countdown. User taps Buoy to acknowledge before deadline. | Immediate local decision without LLM call; `room_incident` classification; touch ack updates Buoys & cancels escalation timer (stale pulse dropped). |
| `0:55–1:25` | **3. Upstream Disconnect & Local Continuity** | Disconnect OpenClaw adapter / WAN. Trigger Warning 2 (higher/persistent heat) or unacknowledged Warning 1. QNX still fires Buoy + local light actuator locally; Control Tower banner shows `ADAPTER DISCONNECTED` / `QNX UNKNOWN` (never falsely stopped). Reconnect adapter. | Adapter outage never blocks QNX local control; durable outbox reconciles authoritative `state_snapshot` (`suppress_obsolete_urgent: true`) with zero duplicate alerts. |
| `1:25–1:50` | **4. Weather-Labeled Case** | Show both indoor and fresh outdoor reading elevated (within configured margin). QNX labels event `weather`, Buoy still displays heat, and upstream escalation is tagged `weather` (`room_fault: false` — does not take room-fault path). | Context-aware classification prevents false room-fault escalations during hot weather. |
| `1:50–2:10` | **5. Unknown-Outdoor Case & Silence** | Outdoor station missing or stale past TTL (`[MISSING/STALE — NEVER COOLING]`). Indoor heat rule runs unchanged with `classification: unknown`; sensor silence shows `UNAVAILABLE` and never triggers false cooling recovery. | WAN/weather failure never suppresses indoor rules; silence never clears an alert. |
| `2:10–2:30` | **6. Grounded OpenClaw Query + Bounded Personality** | Ask OpenClaw: *"What happened in that room?"* Adapter tools (`clawx_explain_room`, `clawx_room_state`, `clawx_event_history`) return grounded readings, classification, ack, escalation, and recovery; show bounded personality deadline (late response rejected by revision/expiry). | Grounded evidence from plugin-owned SQLite; no LLM tokens spent on routine telemetry; stale AI output safely rejected. |
| `2:30–2:45` | **7. Measured QNX Evidence & Close** | Flash measured stage timing table (detection, local display, ack, service delivery separately) + repo/repro summary. | Substantiated engineering evidence rather than unproven latency claims. |

---

## 4. Judging Rubric → Observable Evidence Checklist

*Status column explicitly distinguishes **Verified now** from **Planned (bead tracked)** so no unbuilt work is overstated.*

| Rubric Criterion | Engineering Claim | Observable Artifact(s) | Current Status |
| --- | --- | --- | --- |
| **Implementation (QNX RTOS & Quality)** | Native QNX 8.0 target bring-up, bounded C99 rule engine, QNX IPC (`ChannelCreate`/`MsgSendPulse`/`CLOCK_MONOTONIC` timers), priority separation, durable outbox. | - `engine/` C99 pure state machine + 11 virtual-clock suites (`claw-nx-pxl.6`)<br>- `protocol/v1/` schema + 25 executable fixtures/scenarios (`claw-nx-pxl.3`)<br>- QNX 8.0 QEMU boot + native IPC/timer probe (`claw-nx-pxl.2`)<br>- QNX IPC rule daemon + priority isolation (`claw-nx-pxl.13`)<br>- Durable outbox & restart reconciliation (`claw-nx-pxl.14`) | - `engine/` & `protocol/v1/`: **Verified now**<br>- `.2` QEMU booted (`192.168.122.158`), probe pending SSH key<br>- `.13`, `.14`: **Planned** |
| **Design (Boundaries, Contracts & UI)** | Strict local-vs-WAN separation, authenticated bounded messages (`<= 2048 B`), no second rule engine in UI, accessible status without color/animation. | - [docs/architecture.md](architecture.md)<br>- `protocol/v1/schema.json` & `validator.py` (HMAC-SHA256, `local_lan` vs `wan`)<br>- `bridge/` plugin-owned SQLite adapter (`claw-nx-pxl.7`)<br>- `bridge/console/` Control Tower Console + original SVG Dex (`claw-nx-pxl.11`) | **Verified now** (all unit/integration tests passing) |
| **Impact (User Value & Reusability)** | Brings unsupported microcontrollers into OpenClaw safely; eliminates false room-fault escalations during heatwaves; reusable plugin contract. | - Grounded *"What happened in that room?"* tool responses (`bridge/src/tools.mjs`)<br>- Reusable OpenClaw plugin install/extension guide & clean-host smoke test (`claw-nx-pxl.17`)<br>- Physical ESP8266 + Buoy + local light slice (`claw-nx-pxl.4`, `.5`, `.15`, `.16`) | - Adapter tools & `.17` packaging: **Verified now**<br>- `.4`, `.5`, `.15`, `.16`: **Planned** |
| **Innovation (Deterministic + Agentic Hybrid)** | Deterministic QNX real-time authority paired with bounded, revision-gated OpenClaw reasoning and outdoor-context disambiguation. | - Revision/expiry-gated personality rejection tests (`engine/`, `protocol/v1/`)<br>- Live escalation + bounded personality demo (`claw-nx-pxl.8`)<br>- Measured timing & disconnect fault matrix (`claw-nx-pxl.18`)<br>- Final `< 3 min` video + reproducible bundle (`claw-nx-pxl.9`, `.20`) | - State-machine & protocol gating: **Verified now**<br>- `.8`, `.18`, `.9`, `.20`: **Planned** |
