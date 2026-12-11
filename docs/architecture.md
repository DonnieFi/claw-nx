# claw-nx architecture

Status: architectural contract implemented across `protocol/v1/`, `engine/`, `qnx/`, `firmware/`, and `bridge/`. See [README.md](../README.md), [docs/openclaw-live-trace.md](openclaw-live-trace.md), and [docs/fault-matrix-report.md](fault-matrix-report.md) for verified target measurements.

## Ownership

QNX 8.0 runs on an x86_64 QEMU guest. The ESP8266 sends DHT22 observations over the LAN. The Office Buoy reports its AHT20 separately. An independent weather process fetches optional observations from an authorized Ambient Weather station in Halifax. A stalled fetch cannot hold up the local rule. QNX owns alert state, monotonic deadlines, acknowledgment fanout, recovery and the bounded durable upstream outbox.

Claw Buoy keeps its direct OpenClaw connection alongside a signed UDP interface for QNX alerts, receipts and touch acknowledgments. See the [firmware build](../firmware/claw-buoy-qnx/README.md) for the pinned source and LAN overlay.

The OpenClaw adapter stores device inventory, latest state and event history in its own SQLite database. Its tools can answer queries without invoking a model for each sample. After an outage, the snapshot records the incident state, acknowledgment and outdoor context at capture. It cannot reconstruct a missing sensor sample or prove who touched the screen.

The fixed-priority resource manager dispatches rules at 14r. Separate 10r threads handle UDP input and Buoy output. The 9r worker handles HTTP and persistence. The output queues share a short priority-inheriting lock, released before socket or filesystem calls. UDP is best effort: a requested display is not proof of receipt.

## Alert lifecycle

The [engine defaults](../engine/src/clawx_engine.c) raise Warning 1 at 27 °C sustained for 15 seconds. QNX requests a local alert and starts a 15-second acknowledgment window. A tap cancels that escalation and synchronizes the acknowledgment across Buoys. The underlying condition remains active. Warning 2 can still fire at 30 °C for 10 seconds or on the 120-second persistence deadline. Recovery has a 25.5 °C threshold and 15-second sustain. Sensor silence cannot satisfy recovery.

With fresh outdoor context, a room at least 4 °C warmer than outdoors is classified as a room incident. A smaller difference gives a weather advisory. Missing or stale context yields unknown classification without suppressing the indoor rule.

Telemetry reaches the adapter independently of agent invocation. Optional fresh personality generation has a 15-second real deadline, configurable to three seconds in labeled demo mode. Local defaults are immediate. Revision and expiry checks prevent late agent output from replacing a newer alert or recovered state. Routine cached/local presentation does not consume model tokens; fresh generation does.

## Contracts and recovery

Use stable device/entity IDs, units, observation freshness, event IDs/revisions, bounded messages, authenticated peers, command expiry and application receipts. Sending bytes is distinct from a device applying a command. Duplicate/retried events must not repeat external side effects. Reconnect with an authoritative current snapshot and ordered history; suppress obsolete urgent delivery. Persist enough state for restart recovery and define behavior when storage fills.

## Evidence and limits

Demonstrate unsupported-device enablement, local response, shared acknowledgment, OpenClaw service reach and grounded history queries. Capture measured stage timings and disconnect tests. QNX scheduling does not guarantee wireless delivery bounds. This environmental demonstration cannot infer heater power from temperature, and phone Wi-Fi presence is only a contextual hint. An outdoor comparison is context for that limit. It does not prove a heater is on or off.

Hardware baseline: one assembled Office Buoy (ESP32 + AHT20), five available ESP8266 boards, a planned QNX Pi, and a local Ambient Weather personal weather station in Downtown Halifax whose access is granted for this project. A second Buoy can demonstrate cross-room behavior. Confirm Pi image and networking support before committing to transport dependencies.

## Control tower console

The adapter serves the console at `/console/`. It projects the QNX incident, countdown, sensor freshness, device and response details, and event timeline. A disconnected adapter leaves local control unknown. A completed OpenClaw agent run does not establish that Discord or Home Assistant delivered the request. Verify the message ID and lamp independently.

The console bundles its own assets, including Dex portraits. Text labels convey severity without relying on color or animation.
