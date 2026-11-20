import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";

import { buildViewModel, formatCountdown } from "../console/app.mjs";
import { dexMoodForState, renderDexSvg } from "../console/dex.mjs";
import { loadKeyring, signMessage } from "../src/auth.mjs";
import { createAdapterServer } from "../src/server.mjs";
import { AdapterStore } from "../src/store.mjs";

const HERE = path.dirname(fileURLToPath(import.meta.url));
const REPO = path.resolve(HERE, "../..");
const VALID_DIR = path.join(REPO, "protocol/v1/fixtures/valid");
const KEYRING = loadKeyring(path.join(REPO, "protocol/v1/fixtures/test_keyring.json"));

function loadFixture(name) {
  return JSON.parse(fs.readFileSync(path.join(VALID_DIR, name), "utf8"));
}

test("console static routes serve HTML/CSS/JS and reject path traversal", async () => {
  const store = new AdapterStore({ keyring: KEYRING });
  const srv = createAdapterServer({ store });
  await new Promise((r) => srv.listen(0, "127.0.0.1", r));
  const base = `http://127.0.0.1:${srv.address().port}`;

  try {
    const htmlRes = await fetch(`${base}/`);
    assert.equal(htmlRes.status, 200);
    assert.match(htmlRes.headers.get("content-type"), /text\/html/);
    const html = await htmlRes.text();
    assert.match(html, /CLAW-NX \/\/ CONTROL TOWER CONSOLE/);

    const cssRes = await fetch(`${base}/console/styles.css`);
    assert.equal(cssRes.status, 200);
    const css = await cssRes.text();
    assert.match(css, /@media \(prefers-reduced-motion: reduce\)/);

    const appRes = await fetch(`${base}/console/app.mjs`);
    assert.equal(appRes.status, 200);

    const traversal = await fetch(`${base}/console/..%2Fsrc%2Fstore.mjs`);
    assert.equal(traversal.status, 403);
  } finally {
    await new Promise((r) => srv.close(r));
    store.close();
  }
});

test("projection distinguishes room_incident, weather, stale/missing outdoor, and disconnect", () => {
  const store = new AdapterStore({ keyring: KEYRING });
  try {
    store.ingest(loadFixture("capability_manifest.json"), 1000);
    store.ingest(loadFixture("obs_esp8266_room.json"), 10050);
    store.ingest(loadFixture("obs_outdoor_fresh.json"), 12050);
    store.ingest(loadFixture("cmd_buoy_warning1.json"), 25005);

    const state = store.getRoomState(30000);
    const inv = store.getDeviceInventory(30000);
    const hist = store.getEventHistory({ limit: 20 });

    const vmRoom = buildViewModel({ connected: true, state, inventory: inv, history: hist, refMonoMs: 30000 });
    assert.equal(vmRoom.mood, "room_incident");
    assert.equal(vmRoom.incident.classification.text, "[ROOM INCIDENT]");
    assert.match(vmRoom.incident.countdown, /10\.0s remaining/);
    assert.equal(vmRoom.outdoor.badge.text, "[FRESH]");
    assert.match(vmRoom.dexSvg, /<svg[\s\S]*HOT ROOM[\s\S]*<\/svg>/);

    /* Disconnect marks adapter disconnected and QNX UNKNOWN (never falsely stopped). */
    const vmDisc = buildViewModel({ connected: false, state, inventory: inv, history: hist, refMonoMs: 31000 });
    assert.equal(vmDisc.mood, "disconnected");
    assert.match(vmDisc.statuses.adapter.text, /DISCONNECTED/);
    assert.match(vmDisc.statuses.qnx.text, /UNKNOWN/);

    /* Weather case + stale outdoor explicitly labeled without relying on color/animation. */
    const weatherCmd = loadFixture("cmd_buoy_warning1.json");
    weatherCmd.revision = 2;
    weatherCmd.idempotency_key = "ev1-rev2-weather";
    weatherCmd.params.classification = "weather";
    store.ingest(signMessage(weatherCmd, KEYRING), 31000);

    const stWeather = store.getRoomState(32000);
    const vmWeather = buildViewModel({ connected: true, state: stWeather, inventory: inv, history: hist, refMonoMs: 32000 });
    assert.equal(vmWeather.mood, "weather");
    assert.equal(vmWeather.incident.classification.text, "[WEATHER — NOT ROOM FAULT]");

    const stStaleOut = store.getRoomState(620000);
    const vmStale = buildViewModel({ connected: true, state: stStaleOut, inventory: inv, history: hist, refMonoMs: 620000 });
    assert.match(vmStale.outdoor.badge.text, /STALE.*NEVER COOLING/);

    /* Ack cancels authoritative countdown display. */
    store.ingest(loadFixture("ack_buoy_touch.json"), 33000);
    const stAcked = store.getRoomState(34000);
    assert.equal(formatCountdown(stAcked.active_incident, 34000), "CANCELLED (ACKED)");
    assert.equal(dexMoodForState(stAcked, true), "acked");
  } finally {
    store.close();
  }
});

test("original SVG Lobster Dex portraits render cleanly for every state", () => {
  for (const mood of ["calm", "room_incident", "weather", "acked", "unavailable", "disconnected"]) {
    const svg = renderDexSvg(mood);
    assert.match(svg, /^<svg /);
    assert.match(svg, /<\/svg>$/);
  }
});
