# OpenClaw adapter and storage recommendation

Research date: 2026-11-10. Recommendations are proposed architecture, not verified implementation. Companion: home-assistant-esphome-research.md.

## Findings from primary sources

OpenClaw supports native plugins with agent tools, hooks, and other capabilities. Its documented plugin interface supports tool registration and authenticated plugin HTTP routes / custom Gateway RPC extensions. This makes a small claw-nx plugin a plausible supported extension point; installed Gateway version and SDK compatibility must be checked before implementation. Source: https://docs.openclaw.ai/plugins/building-plugins

OpenClaw's documented agent memory is workspace Markdown plus memory search infrastructure. That is not evidence of a built-in device registry, authoritative live sensor-state store, or telemetry recorder. Do not equate agent memory with a home automation database. Source: https://docs.openclaw.ai/concepts/memory

## Recommended division

Use a QNX orchestrator and a small OpenClaw-side adapter. QNX owns live device state, configured alert rules, timers, acknowledgments, recovery, and a bounded durable event outbox. The adapter owns an upstream projection of devices, recent state and history, plus agent-accessible tools. OpenClaw remains the central user/service interface; QNX remains authoritative for physical event lifecycle. This is a design recommendation inferred from the sources and participant requirements.

A plugin-owned SQLite database on the OpenClaw host is a reasonable initial choice, subject to that host's runtime support. Do not modify OpenClaw internal database tables. Store device identity/capabilities, latest readings with units and freshness, event transitions, and command delivery status. Keep raw telemetry out of the LLM context unless queried. QNX storage should initially be a bounded append journal/outbox; confirm filesystem behavior and library support on the actual QNX image rather than assuming SQLite is present there.

Suggested tools: list devices, get room state, get event history, request approved mascot presentation. These names describe our proposed API, not existing OpenClaw tools. Agent presentation requests carry event ID, event revision, and expiry; QNX rejects stale or incompatible responses. Upstream delivery carries stable event identity and sequence so retries do not duplicate alerts.

Do not implement a database without an adapter: storage cannot provide device discovery, validated commands, subscriptions, or event delivery by itself. A prototype could begin with in-memory latest state, but outage/restart recovery requires explicit persistence.

## Agreed demonstration behavior

One QNX Pi, an ESP8266 with DHT11, one assembled Claw Buoy and a planned second; eventual two or three Buoys. QNX communicates directly with Buoys on local Wi-Fi, independently of the OpenClaw Gateway. Cross-room alerts use lobster Dex mascots. Home Assistant lighting and Discord are reached through OpenClaw-side integrations; those exact installed interfaces still need verification.

A configured temperature/duration condition raises a local alert immediately. Any Buoy acknowledges through QNX and all Buoys reflect that acknowledgment. No acknowledgment within 15 seconds escalates. A higher temperature/duration or persistent-temperature condition triggers all configured paths without an acknowledgment wait. Sustained cooling below a separate recovery threshold clears the alert automatically. Numerical temperature/duration values are not decided.

OpenClaw receives telemetry independently of whether an LLM is invoked. Personality generation is optional/asynchronous with a 15-second real deadline, configurable to 3 seconds in labeled demo mode. QNX displays the local presentation first, and late responses cannot replace a newer severity or cleared event. Escalation and personality generation are separate policies: requesting generated personality itself uses an LLM, so token-free routine operation requires cached/local personality or no generation request.

Heater is unconnected: readings establish temperature, not heater power state. Phone Wi-Fi presence is a contextual hint, not proof of occupancy. Local Wi-Fi and remote service paths have variable delivery times; deterministic QNX decisions do not create hard end-to-end wireless guarantees.

## Verification before implementation

Confirm QNX image/network support, direct Buoy protocol/firmware additions, exact OpenClaw installed version and plugin SDK, Home Assistant light control, Discord delivery, and supported SQLite runtime. Prototype authenticated state/event ingestion and one read-only agent tool. Replay duplicate events and stale personality responses; verify no repeated escalation or rollback of current alert state.
