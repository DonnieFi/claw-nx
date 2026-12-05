# claw-nx architecture

Status: architectural contract implemented across `protocol/v1/`, `engine/`, `qnx/`, `firmware/`, and `bridge/`. See [README.md](../README.md), [docs/openclaw-live-trace.md](openclaw-live-trace.md), and [docs/fault-matrix-report.md](fault-matrix-report.md) for verified target measurements.

## Ownership

One QNX Pi orchestrates room devices. ESP8266 firmware acquires DHT22 observations; QNX adapters normalize them alongside Claw Buoy observations and one outdoor weather observation. The outdoor source is a neighbor's weather station, reached only with their permission through a public share ID or a local console API. The station brand and feed are not chosen yet. Weather ingress is its own process, lower priority than rule evaluation, and it uses the same bounded message path as the room sensors. A stalled weather fetch must not delay an indoor decision. QNX owns current device/alert state, local rule evaluation, monotonic deadlines, acknowledgment fanout, recovery and a bounded durable upstream outbox. Network and disk work must not block the rule execution path. Use bounded IPC queues with explicit overload behavior, monotonic rule timers, and justified thread priorities. Select QNX-native message passing where it serves these boundaries; a custom resource manager is optional and requires a concrete interface need. Validate behavior under CPU/I/O load and upstream adapter restart, separating local evaluation timing from wireless delivery timing.

Claw Buoy retains its existing OpenClaw connection and gains an independent authenticated local interface for QNX alerts and acknowledgment. This firmware work must be validated on physical hardware; no direct listener was identified during initial inspection. Transport remains a design decision.

An OpenClaw-side adapter maintains device inventory, latest state and event history, preferably with plugin-owned SQLite if the host runtime supports it. It exposes agent tools and service coordination without invoking a model for every sample. QNX remains authoritative for the physical alert lifecycle. Do not modify OpenClaw internal database schemas.

## Alert lifecycle

A configured temperature/duration condition raises warning one, displays a local mascot immediately, and starts a 15-second acknowledgment window. Acknowledgment from any Buoy updates all Buoys and does not clear the underlying condition. An unacknowledged warning escalates upstream. A higher-temperature/duration or persistent-temperature rule raises warning two and dispatches all paths without an acknowledgment wait. Sustained cooling below a lower recovery threshold clears the alert automatically. Exact thresholds and durations remain configurable and undecided. Sensor silence is unavailable, never cooling.

Outdoor context classifies a sustained indoor heat event. Indoor above threshold while the outdoor reading is meaningfully cooler is a room incident and follows the warning path above. Indoor and outdoor both elevated is weather: the local display may still show heat, and escalation to Discord and lights is labeled weather rather than a room fault. The margin is undecided. A missing or stale outdoor reading is unknown context. Indoor rules then run unchanged, and the outdoor gap does not count as cooling or as a reason to suppress the indoor alert.

Telemetry reaches the adapter independently of agent invocation. Optional fresh personality generation has a 15-second real deadline, configurable to three seconds in labeled demo mode. Local defaults are immediate. Revision and expiry checks prevent late agent output from replacing a newer alert or recovered state. Routine cached/local presentation does not consume model tokens; fresh generation does.

## Contracts and recovery

Use stable device/entity IDs, units, observation freshness, event IDs/revisions, bounded messages, authenticated peers, command expiry and application receipts. Sending bytes is distinct from a device applying a command. Duplicate/retried events must not repeat external side effects. Reconnect with an authoritative current snapshot and ordered history; suppress obsolete urgent delivery. Persist enough state for restart recovery and define behavior when storage fills.

## Evidence and limits

Demonstrate unsupported-device enablement, local response, shared acknowledgment, OpenClaw service reach and grounded history queries. Capture measured stage timings and disconnect tests. QNX scheduling does not guarantee wireless delivery bounds. This environmental demonstration cannot infer heater power from temperature, and phone Wi-Fi presence is only a contextual hint. An outdoor comparison is context for that limit. It does not prove a heater is on or off.

Hardware baseline: one assembled Office Buoy (ESP32 + AHT20), five available ESP8266 boards, a planned QNX Pi, and a local Ambient Weather personal weather station in Downtown Halifax whose access is granted for this project. A second Buoy can demonstrate cross-room behavior. Confirm Pi image and networking support before committing to transport dependencies.

## Control tower console

Planned scope: one instrument-panel overview with room telemetry, the outdoor reading and its freshness, device rack, active incident/countdown, local and upstream response status, and event timeline; expandable device/incident details. The panel shows whether the active heat event was classified as a room incident or as weather. The adapter supplies snapshots and event updates. The console is a projection, never a second alert engine. Display countdowns from authoritative deadlines and reconcile on reconnect. Distinguish device reachability, adapter connectivity, QNX health and observation freshness; an unreachable QNX status is unknown, not proof it stopped executing.

Style: original retro-futurist phosphor instrumentation and lobster Dex portraits, with restrained scanlines and reduced-motion support. Severity must remain readable without color or animation. Verify OpenClaw embedding support before selecting deployment; otherwise serve a companion interface. Track implementation in claw-nx-pxl.11, dependent on adapter task claw-nx-pxl.7. Demonstration integration is optional until core paths work.
