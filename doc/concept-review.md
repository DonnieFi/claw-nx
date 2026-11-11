# QNX device orchestration: concept and review

## Intent clarified by the participant

QNX is the local orchestrator for home devices: it owns device integration, routine decisions, timing, logging, and control. OpenClaw is the upstream agent service and intended central store. Connecting devices that are not already OpenClaw-enabled is a primary goal. Continuity during outages and operation without LLM tokens are additional benefits. The participant's analogy is the relationship between ESPHome and Home Assistant; this expresses the intended division of responsibilities, not verified protocol compatibility.

Pitch: QNX brings deterministic device orchestration to an OpenClaw home, making more devices available to the agent while running ordinary control locally without LLM calls.

## Proposed responsibility boundary

- Devices expose measurements and capabilities through QNX adapters.
- QNX owns live device state, local rules, schedules, output permissions, fault handling, and a durable outbound event buffer.
- OpenClaw provides agent interaction, higher-level requests, and centralized history if its storage capabilities support that role. Those capabilities have not been verified in this review.
- QNX initiates an upstream client connection; OpenClaw acts as server on that connection. QNX can independently be a server to downstream devices. Transport roles do not determine control authority.
- Telemetry always targets OpenClaw. During disconnection QNX buffers it, then forwards on recovery subject to explicit retention limits. Uninterrupted delivery during an outage cannot be promised.
- Routine local decisions use no LLM tokens. Agent reasoning may use tokens.

## Critique and demonstration

The concept is stronger as an orchestrator than as a UART bridge. Its distinguishing demonstration should combine device onboarding, local orchestration, and agent interaction. Show an otherwise unsupported device becoming visible to OpenClaw, a local rule controlling it without an LLM call, an agent request passing through QNX's control policy, and buffered telemetry reaching the server after an outage.

The hardest questions are why a separate QNX host improves on device-local firmware, how adapters avoid becoming one-off integrations, and how QNX and OpenClaw reconcile commands and state after reconnection. Define a small capability model, command expiry, event identity, acknowledgment/retry behavior, rule ownership, and recovery semantics. Demonstrate bounded response timing without claiming unproven hard guarantees. A home-brain analogy is a product ambition, not evidence of automotive-grade safety.

Start with one non-native device adapter and one existing OpenClaw-facing integration. This tests the central claim before broadening device support.

## Hackathon research

Sources read in the preceding review:

- https://qnx.devpost.com/ — event overview, submission requirements, and judging criteria.
- https://qnx.devpost.com/rules — official rules.

The published deadline is December 15, 2026, 2 p.m. EST. Submission requires a public open-source repository, reproducible QNX build/run instructions, and a public YouTube demonstration shorter than three minutes. A submission selects one category. Robotics & Medical is a plausible fit for demonstrated timing/reliability; Low-level Software specifically calls for board support or DDK drivers. Category fit remains dependent on the implementation.

Judging covers technological implementation, design, potential impact, and innovation/AI creativity. The project's strongest argument is the useful pairing of deterministic local execution and agent-level reasoning. Prove both device enablement and orchestration rather than relying on ecosystem branding.

## Evidence limits

Reviewed README.md, docs/architecture.md, qnx/README.md, bridge/README.md, folder inventory, and the Beads epic. These describe intended architecture; no running implementation is present. Earlier native session content has not been recovered. This note records the current conversation and reviewed project documents, not a reconstruction of earlier sessions.
