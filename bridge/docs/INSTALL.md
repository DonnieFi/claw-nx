# Installing & Extending the `claw-nx` OpenClaw Adapter

## Supported & Pinned Versions

- **Node.js:** `>=22.5.0` (uses built-in `node:sqlite`, zero third-party npm dependencies; verified on **Node v26.13.0**).
- **OpenClaw:** `2026.x` public plugin interface (`openclaw.plugin.json` + `register(api)` calling `api.registerTool(...)`; host CLI baseline verified with `clawhub@0.26.0`; live OpenClaw gateway load uses the documented public plugin API without touching internal OpenClaw DB schemas).
- **Protocol:** `claw-nx` Protocol `v1.0.0` (`protocol/v1/schema.json`).

## Clean Install

Install only the public runtime bundle (automatically excludes `.env`, keyrings, credentials, and `.sqlite` databases):

```bash
node bridge/scripts/install.mjs --install "$HOME/.openclaw/plugins/claw-nx-adapter"
```

Create a **local, non-tracked** peer keyring outside the repository (start from [keyring.example.json](../examples/second-device/keyring.example.json)) and configure the plugin using a **plugin-owned** SQLite path:

```json
{
  "plugins": {
    "load": { "paths": ["~/.openclaw/plugins/claw-nx-adapter"] },
    "entries": {
      "claw-nx-adapter": {
        "enabled": true,
        "config": {
          "dbPath": "~/.local/share/claw-nx/adapter.sqlite",
          "keyringPath": "~/.config/claw-nx/keyring.secrets.json",
          "listenHost": "127.0.0.1",
          "listenPort": 8787,
          "escalation": { "liveDelivery": false, "enableGeneration": false }
        }
      }
    }
  }
}
```

Create the database parent directory first. Merge these settings into your existing configuration and run `openclaw config validate`. For a guest, use an SSH reverse tunnel to the loopback listener. Restrict access to the console and its read APIs. A peer keyring authenticates incoming frames only.

For live delivery, configure `escalation.agentModel` as `openclaw/bernie`, `discordAccount` as `bernie`, and the intended Discord target and lamp before enabling `liveDelivery`. Provision unique keys for each peer. Keep the sample keys for simulation only. QNX controls Buoy alerts and deadlines. The plugin hosts the console and asks Bernie to perform external actions. A request to Bernie alone cannot confirm physical flashes.

## Clean Uninstall

Removes the installed plugin directory (and optionally the plugin-owned SQLite DB + WAL/SHM files) without touching any OpenClaw internal files:

```bash
node bridge/scripts/install.mjs --uninstall \
  "$HOME/.openclaw/plugins/claw-nx-adapter" \
  "$HOME/.local/share/claw-nx/adapter.sqlite"
```

## Documented Agent Tools

All four tools query the plugin-owned SQLite projection and never invoke a model per sensor sample:

| Tool | Inputs | Returns |
| --- | --- | --- |
| `clawx_device_inventory` | `{ now_mono_ms? }` | Registered devices, `local_lan` vs `wan`, `required_for_local_control`, `demo_scope`, live freshness, latest readings |
| `clawx_room_state` | `{ now_mono_ms? }` | Indoor sensor readings + freshness, Downtown Halifax outdoor reading + freshness (`fresh`/`stale`/`missing`, `counts_as_cooling: false`), active incident & `room_incident` vs `weather` vs `unknown` label |
| `clawx_event_history` | `{ event_id?, kind?, limit? }` | Deduplicated chronological observations, alerts, receipts, acknowledgments, and snapshots |
| `clawx_explain_room` | `{ now_mono_ms?, limit? }` | Grounded state + chronological timeline answering *"What happened in that room?"* |

## Extending with a Second Device (Zero Core Rule Changes)

See [bridge/examples/second-device/README.md](../examples/second-device/README.md) for adding `esp8266.kitchen.1` (`room.kitchen.dht11`) purely through the `protocol/v1` contract.

## Running Clean-Host Smoke, Replay & Outage Tests

```bash
npm --prefix bridge test
```

## Live delivery through Bernie

The plugin serves the console and stores events locally. In the plugin's `escalation` configuration, set `liveDelivery` to true, `agentModel` to `openclaw/bernie`, `discordAccount` to `bernie`, and supply the intended `discordTarget` and `haEntityId`. Configure Home Assistant access in Bernie. Remove legacy `haToken`, `discordWebhookUrl` and `httpTimeoutMs` settings before upgrading.

With live delivery enabled, a missing agent route blocks dispatch. Alternate agents and accounts are unsupported. A gateway failure leaves the signed event in history and records the failed agent attempt. No automatic retry goes to another agent or direct service. Recovery requests also use Bernie. Check the returned device result separately from the agent's HTTP status.
