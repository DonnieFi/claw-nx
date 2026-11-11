# Home Assistant and ESPHome lessons for claw-nx

Research date: 2026-11-10. Scope: official architecture and interface documentation; recommendations below are design proposals, not implemented capabilities.

## Recommendation

Build a small OpenClaw-side adapter plus durable event storage, with QNX retaining the authoritative local rule engine and current alert state. Treat the adapter as a device integration, not a prompt for every sensor sample. The Home Assistant/ESPHome pattern is useful because it separates firmware and device capabilities, integration and current state, automation, and historical storage. Do not reproduce all of Home Assistant or assume OpenClaw already provides a device-state database.

For the first demo, use an explicit small device inventory and one versioned local protocol. Add discovery after reliable commands, acknowledgments, and reconnection work. Keep ESPHome compatibility as an optional adapter rather than making its protocol the entire claw-nx architecture.

## What the primary sources establish

### Direct API versus MQTT

ESPHome's native API is a direct custom TCP protocol using Protocol Buffers; the official page links its schema and the Python aioesphomeapi client. It supports encryption, bounded send queues, and configurable connection limits. This is a model for a typed device contract, but adopting it on QNX would require an implementation and dependency feasibility check. It is not generic JSON-over-TCP. [ESPHome Native API](https://esphome.io/components/api/)

ESPHome also supports MQTT through a broker. It publishes availability via retained birth/last-will status messages and supports retained Home Assistant discovery metadata. Retained discovery requires removal of obsolete records or stale entities can return. MQTT adds a broker dependency, so hosting that broker on an OpenClaw machine would not satisfy the desired independent QNX-to-Buoy path. [ESPHome MQTT](https://esphome.io/components/mqtt/)

**Design inference:** use direct local connections for the initial QNX/Buoy alert path. MQTT remains a reasonable telemetry/integration option if a local broker is deliberately accepted and tested; it is not required merely to borrow Home Assistant's state model.

### Discovery and device capabilities

Home Assistant's ESPHome integration can discover devices or accept a manually configured host, then connects through the native API. ESPHome supports ESP8266 as well as ESP32. The integration documents entities, events, device actions, and access to Home Assistant data; the relationship is bidirectional, not just sensor upload. [Home Assistant ESPHome integration](https://www.home-assistant.io/integrations/esphome/)

Home Assistant MQTT discovery separates device metadata and entity configuration, with identifiers and availability/state topics. Discovery metadata is a description of capabilities, not proof a device is currently reachable. [Home Assistant MQTT](https://www.home-assistant.io/integrations/mqtt/)

**Proposed claw-nx model:** device ID, room, firmware/protocol version, capabilities, and authenticated connection belong to the device record. Temperature and humidity are separate entities with units, observed time, received time, quality, and freshness. Alert state and acknowledgment state are separate records; neither should be inferred from a mascot animation.

### Local automation and continuity

ESPHome supports triggers, conditions, and actions in firmware. The architectural lesson is to put time-sensitive behavior where it can execute without a central reasoning round trip. ESPHome already has local automation; it should not be portrayed as intrinsically dependent on an LLM or Home Assistant for every decision. [ESPHome automations](https://esphome.io/automations/)

ESPHome native API also has a configurable reboot timeout when no authenticated API client connects; it can be disabled. Broker/API recovery policies must be reviewed when choosing firmware for offline continuity. [ESPHome Native API configuration](https://esphome.io/components/api/#configuration-variables)

**Design inference:** QNX owns the cross-device state machine and monotonic timers. Buoy owns immediate rendering and acknowledgment capture. Device-local fallback can indicate loss of its QNX coordinator, but should not invent an all-clear state. QNX's deterministic scheduling does not bound Wi-Fi delivery latency or establish sensor truth.

### Current state and historical storage are different responsibilities

Home Assistant separates its state/event architecture from historical recording. Recorder stores entity changes and events; current state remains available without Recorder, while history and statistics depend on it. SQLite is the documented default and recommended database. [Home Assistant Core architecture](https://contributors.home-assistant.io/architecture/core/), [Recorder](https://www.home-assistant.io/integrations/recorder/)

Home Assistant's authenticated WebSocket API supports event subscriptions and service calls. An adapter can use an official API instead of writing directly to Home Assistant's database. [WebSocket API](https://contributors.home-assistant.io/core/internals/websocket-api/)

**Design inference:** start with SQLite on the OpenClaw host for device inventory, latest state, alert/event history, and delivery deduplication, if the selected OpenClaw extension does not already supply equivalent storage. Keep QNX's bounded durable outbound journal independent. A database does not replace the adapter or transport, and agent conversation memory should not be the authoritative temperature or acknowledgment store. QNX persistence implementation and storage availability remain to be verified separately.

## Suggested minimum interface

Use versioned messages and stable identifiers:

- `device.describe`: identity, room, capabilities, protocol version.
- `observation`: entity, value/unit, observation time, sequence, quality.
- `alert.changed`: alert ID/revision, severity, trigger evidence, state, deadlines.
- `alert.acknowledge`: alert ID/revision, originating Buoy, idempotency key.
- `presentation.request/response`: alert revision, allowed mascot choices, text, expiry.
- `delivery.receipt`: accepted/applied/failed status, distinct from merely sending bytes.
- `state.snapshot`: authoritative current state after reconnect, followed by ordered historical events.

These names are proposed claw-nx concepts, not ESPHome or OpenClaw API names. Authenticate local clients, bound payloads/queues, reject expired commands, and make side-effect requests idempotent. Use delivery deadlines without claiming simultaneous arrival at every endpoint.

## Applying this to the agreed demo

QNX evaluates temperature-and-duration rules. First warning immediately updates local Buoys and starts the 15-second acknowledgment window. Acknowledgment updates all Buoys without declaring temperature safe. No acknowledgment escalates; a second warning dispatches all configured alert paths immediately. Sustained cooling clears the alert. Sensor silence becomes unavailable, never recovered.

Publish telemetry and lifecycle events continuously to the adapter without invoking the LLM for each sample. Invoke the agent for bounded personalization and escalation. Late personality responses must carry alert revision and expiry so they cannot overwrite a second warning or a recovered display. On reconnect, save history but suppress obsolete light flashes/messages; expose current status and a historical summary instead.

Home Assistant light control and Discord delivery should be observable adapter outcomes. If OpenClaw performs those actions, record request/receipt/error separately. Do not assume an agent can reliably meet an urgent deadline; local visual alerts must already be present.

## Open questions for the OpenClaw-side investigation

Which supported extension mechanism provides long-lived telemetry ingestion, agent tools for querying state/history, bounded personality requests, and delivery callbacks? Does existing storage meet device-state/history needs? Does Claw Buoy permit an independent authenticated local control endpoint alongside its gateway connection? None of these are answered by Home Assistant or ESPHome documentation.
