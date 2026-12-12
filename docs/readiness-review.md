# Readiness review · 12 December 2026

## Release decision

Keep the repository private until all deployed peers use independent secrets unrelated to the tracked fixtures. Changing example files cannot revoke keys in Git history. Remove unused peers, coordinate the gateway and device changes, then repeat the signed tests. The reviewed adapter refuses live delivery with missing keys or known example secrets. This check only applies after installation. Restrict the console to loopback or a trusted tunnel. Review identifying information in historical traces, the issue export, generated overview and target notes before publication.

## What was exercised

- **Physical input.** Two live, signed Office ESP8266/DHT22 packets reached the QNX 8.0 x86_64 guest over UDP via a temporary relay. The isolated adapter showed both as fresh at 24.8°C, with 34.0% and 33.9% RH. The sensor supplied uptime in its UTC fields. Freshness uses elapsed time.
- **Physical output.** A separate synthetic 28.5°C input with zero sustain and a 60-second ACK window triggered a signed warning on the Office Buoy. The operator tapped it. QNX accepted the signed ACK and sent `sync_ack`. A synthetic 21.5°C recovery returned QNX to normal. The board reported applied receipts for display, sync and clear. The reviewed ESP-IDF 5.4.2 source built without private overrides. The board ran its existing firmware.
- **Isolated gateway.** With the test gateway stopped, QNX maintained a warning through a simulated signed ACK. After restart the plugin exposed the ACK and fresh outdoor context to the room and history tools. A separate unacknowledged incident delivered once in mock mode. A final clean install served all seven console and documentation routes, including this review. A shorter run missed the first ACK in history when recovery advanced before reconnect. A snapshot describes current state and cannot reconstruct every missed transition.
- **Ownership.** QNX evaluates rules, handles deadlines and exchanges signed Buoy messages. The OpenClaw adapter hosts the console. Live Discord and Home Assistant requests require `openclaw/bernie`. Route tests used a stub gateway. This review sent no live notification or lamp command. A heated-sensor run and visible lamp confirmation are still outstanding.
- **Timers.** The [codelab](codelab-qnx-slow-fetch-vs-rule.md) self-test and both default 15-second windows ran in the guest. In a separate restart test, a six-second deadline fired 6.04 seconds from the first warning despite restarting the daemon halfway through. State v3 stores monotonic deadlines and reads v2. A missing deadline or detected clock reset starts a new window. Uptime alone cannot reliably distinguish every OS reboot. Back up state before upgrading because older readers cannot read v3.

## Reproduction

Use Node 26 for the host checks. Run the repository suites in [AGENTS.md](../AGENTS.md). Tear is isolated from the runtime package.

```sh
npm --prefix tests/tear ci --ignore-scripts --omit=optional
npm --prefix tests/tear test
# Single property and optional replay token
npm --prefix tests/tear test -- recovery
scripts/qnx-rehearsal.sh qnxuser@GUEST_IP > report.json
```

59 host tests passed including 16 adapter tests. Tear 0.3.1 ran 200 cases per property with seed 1212. It reproduced obsolete escalation after recovery and cached ACK guidance on disconnect before the fixes. The other properties exercise duplicate ACKs, recent history, Bernie routing, retired boots and sensor selection.

The SDP built six targets for both x86_64 and aarch64le. Two runs of the updated x86_64 QEMU matrix passed all seven functional scenarios, including receipt forwarding and rejection of a bad signature. Check both `all_passed` and `all_within_budgets`.

| QEMU stage | Budget | First run misses | Repeat misses | Repeat maximum |
| --- | ---: | ---: | ---: | ---: |
| Client write and evaluation | 10 ms | 18/125 | 0/125 | 4.762 ms |
| Buoy loopback fanout | 15 ms | 0/15 | 0/15 | 1.119 ms |
| ACK to sync loopback | 15 ms | 0/15 | 0/15 | 0.337 ms |
| Durable outbox and HTTP | 50 ms | 15/15 | 0/15 | 28.523 ms |

These results include host scheduling noise. They do not establish wireless or bare-metal timing bounds. The historical serial harness requires an isolated, prestarted daemon and explicit `--serial-test`. Its serial ACKs cannot establish human touch or an outage. Only its authentication helper and startup guard were exercised in this review.
