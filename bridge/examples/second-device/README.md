# Extension Example: Adding a Second Room Sensor (`room.kitchen.dht11`)

This example demonstrates adding a second physical sensor (`esp8266.kitchen.1`) through the `protocol/v1` contract **without modifying any core rule code (`engine/`) or adapter code (`bridge/src/`)**.

## Steps

1. Add a peer entry for `esp8266.kitchen.1` to your local (untracked) keyring, using [keyring.example.json](keyring.example.json) as a template (replace placeholder secrets locally; never commit real keys).
2. Publish an updated signed `capability_manifest` ([manifest.json](manifest.json)) containing both `room.office.dht11` and `room.kitchen.dht11`.
3. Stream signed `sensor_observation` messages ([obs_kitchen.json](obs_kitchen.json)) to `POST /ingest`.
4. Query `clawx_device_inventory` and `clawx_room_state` — both rooms appear automatically with independent boot-epoch/sequence tracking and freshness evaluation.
