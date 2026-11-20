import { DatabaseSync } from "node:sqlite";
import { verifyMessage } from "./auth.mjs";

const DEFAULT_OUTDOOR_MARGIN_C = 4.0;

export class AdapterStore {
  constructor({ dbPath = ":memory:", keyring = null, outdoorMarginC = DEFAULT_OUTDOOR_MARGIN_C } = {}) {
    this.dbPath = dbPath;
    this.keyring = keyring;
    this.outdoorMarginC = outdoorMarginC;
    this.db = new DatabaseSync(dbPath);
    if (dbPath !== ":memory:") {
      this.db.exec("PRAGMA journal_mode = WAL;");
    }
    this.db.exec("PRAGMA foreign_keys = ON;");
    this._initSchema();
  }

  _initSchema() {
    this.db.exec(`
      CREATE TABLE IF NOT EXISTS devices (
        entity_id TEXT PRIMARY KEY,
        device_id TEXT NOT NULL,
        capability TEXT NOT NULL,
        locality TEXT NOT NULL,
        required_for_local_control INTEGER NOT NULL,
        demo_scope TEXT NOT NULL,
        permission_basis TEXT NOT NULL,
        units_json TEXT NOT NULL,
        updated_mono_ms INTEGER NOT NULL
      );

      CREATE TABLE IF NOT EXISTS sensor_latest (
        entity_id TEXT PRIMARY KEY,
        device_id TEXT NOT NULL,
        location_scope TEXT NOT NULL,
        locality TEXT NOT NULL,
        boot_id TEXT NOT NULL,
        last_seq INTEGER NOT NULL,
        observed_mono_ms INTEGER NOT NULL,
        observed_utc TEXT NOT NULL,
        freshness_ttl_ms INTEGER NOT NULL,
        quality TEXT NOT NULL,
        readings_json TEXT NOT NULL,
        units_json TEXT NOT NULL
      );

      CREATE TABLE IF NOT EXISTS incidents (
        event_id INTEGER PRIMARY KEY,
        revision INTEGER NOT NULL,
        state TEXT NOT NULL,
        classification TEXT NOT NULL,
        acked INTEGER NOT NULL,
        ack_deadline_mono_ms INTEGER,
        updated_mono_ms INTEGER NOT NULL,
        updated_utc TEXT NOT NULL
      );

      CREATE TABLE IF NOT EXISTS events (
        id INTEGER PRIMARY KEY AUTOINCREMENT,
        dedupe_key TEXT NOT NULL UNIQUE,
        kind TEXT NOT NULL,
        entity_id TEXT,
        event_id INTEGER,
        revision INTEGER,
        mono_ms INTEGER NOT NULL,
        utc TEXT NOT NULL,
        summary TEXT NOT NULL,
        payload_json TEXT NOT NULL
      );

      CREATE TABLE IF NOT EXISTS reconcile_meta (
        key TEXT PRIMARY KEY,
        value TEXT NOT NULL
      );
    `);
  }

  close() {
    this.db.close();
  }

  _getMeta(key) {
    const row = this.db.prepare("SELECT value FROM reconcile_meta WHERE key = ?").get(key);
    return row ? row.value : null;
  }

  _setMeta(key, value) {
    this.db
      .prepare("INSERT INTO reconcile_meta(key, value) VALUES (?, ?) ON CONFLICT(key) DO UPDATE SET value = excluded.value")
      .run(key, String(value));
  }

  _insertEvent({ dedupeKey, kind, entityId = null, eventId = null, revision = null, monoMs, utc, summary, payload }) {
    const res = this.db
      .prepare(`
        INSERT OR IGNORE INTO events
          (dedupe_key, kind, entity_id, event_id, revision, mono_ms, utc, summary, payload_json)
        VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)
      `)
      .run(dedupeKey, kind, entityId, eventId, revision, monoMs, utc, summary, JSON.stringify(payload));
    return res.changes > 0;
  }

  ingest(message, nowMonoMs = Date.now()) {
    const authRes = verifyMessage(message, this.keyring);
    if (!authRes.ok) {
      return { status: "rejected", reason: authRes.reason };
    }

    switch (message.kind) {
      case "capability_manifest":
        return this._ingestManifest(message);
      case "sensor_observation":
        return this._ingestObservation(message, nowMonoMs);
      case "actuator_command":
        return this._ingestCommand(message, nowMonoMs);
      case "command_receipt":
        return this._ingestReceipt(message);
      case "ack_event":
        return this._ingestAck(message);
      case "state_snapshot":
        return this._ingestSnapshot(message);
      default:
        return { status: "ignored", reason: `unsupported_kind:${message.kind}` };
    }
  }

  _ingestManifest(msg) {
    const stmt = this.db.prepare(`
      INSERT INTO devices
        (entity_id, device_id, capability, locality, required_for_local_control, demo_scope, permission_basis, units_json, updated_mono_ms)
      VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)
      ON CONFLICT(entity_id) DO UPDATE SET
        device_id = excluded.device_id,
        capability = excluded.capability,
        locality = excluded.locality,
        required_for_local_control = excluded.required_for_local_control,
        demo_scope = excluded.demo_scope,
        permission_basis = excluded.permission_basis,
        units_json = excluded.units_json,
        updated_mono_ms = excluded.updated_mono_ms
    `);
    for (const dev of msg.devices) {
      stmt.run(
        dev.entity_id,
        dev.device_id,
        dev.capability,
        dev.locality,
        dev.required_for_local_control ? 1 : 0,
        dev.demo_scope,
        dev.permission_basis,
        JSON.stringify(dev.units ?? {}),
        msg.sent_mono_ms
      );
    }
    this._insertEvent({
      dedupeKey: `manifest:${msg.peer_id}:${msg.sent_mono_ms}`,
      kind: msg.kind,
      monoMs: msg.sent_mono_ms,
      utc: msg.sent_utc,
      summary: `Registered ${msg.devices.length} device capabilities`,
      payload: msg,
    });
    return { status: "accepted", devices: msg.devices.length };
  }

  _ingestObservation(msg, nowMonoMs) {
    const prev = this.db.prepare("SELECT boot_id, last_seq FROM sensor_latest WHERE entity_id = ?").get(msg.entity_id);
    let rebootDetected = false;
    if (prev) {
      if (prev.boot_id === msg.boot_id) {
        if (msg.seq === prev.last_seq) {
          return { status: "ignored", reason: "duplicate_observation" };
        }
        if (msg.seq < prev.last_seq) {
          return { status: "rejected", reason: "out_of_order_observation" };
        }
      } else {
        if (msg.seq !== 1) {
          return { status: "rejected", reason: "reboot_expected_seq_1" };
        }
        rebootDetected = true;
      }
    }

    this.db
      .prepare(`
        INSERT INTO sensor_latest
          (entity_id, device_id, location_scope, locality, boot_id, last_seq, observed_mono_ms, observed_utc, freshness_ttl_ms, quality, readings_json, units_json)
        VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
        ON CONFLICT(entity_id) DO UPDATE SET
          device_id = excluded.device_id,
          location_scope = excluded.location_scope,
          locality = excluded.locality,
          boot_id = excluded.boot_id,
          last_seq = excluded.last_seq,
          observed_mono_ms = excluded.observed_mono_ms,
          observed_utc = excluded.observed_utc,
          freshness_ttl_ms = excluded.freshness_ttl_ms,
          quality = excluded.quality,
          readings_json = excluded.readings_json,
          units_json = excluded.units_json
      `)
      .run(
        msg.entity_id,
        msg.device_id,
        msg.location_scope,
        msg.locality,
        msg.boot_id,
        msg.seq,
        msg.observed_mono_ms,
        msg.observed_utc,
        msg.freshness_ttl_ms,
        msg.quality,
        JSON.stringify(msg.readings),
        JSON.stringify(msg.units)
      );

    const tempStr = typeof msg.readings?.temp_c === "number" ? `${msg.readings.temp_c}C` : msg.quality;
    this._insertEvent({
      dedupeKey: `obs:${msg.entity_id}:${msg.boot_id}:${msg.seq}`,
      kind: msg.kind,
      entityId: msg.entity_id,
      monoMs: msg.observed_mono_ms,
      utc: msg.observed_utc,
      summary: `${msg.location_scope} ${msg.entity_id} reported ${tempStr}`,
      payload: msg,
    });

    const stale = msg.quality === "unavailable" || nowMonoMs - msg.observed_mono_ms > msg.freshness_ttl_ms;
    return {
      status: rebootDetected ? "accepted_after_reboot" : stale ? "stale" : "accepted",
      freshness: stale ? (msg.location_scope === "outdoor" ? "stale" : "unavailable") : "fresh",
    };
  }

  _ingestCommand(msg, nowMonoMs) {
    const inserted = this._insertEvent({
      dedupeKey: `cmd:${msg.idempotency_key}`,
      kind: msg.kind,
      entityId: msg.target_entity_id,
      eventId: msg.event_id,
      revision: msg.revision,
      monoMs: msg.issued_mono_ms,
      utc: msg.issued_utc,
      summary: `${msg.action} -> ${msg.target_entity_id} (event ${msg.event_id} rev ${msg.revision})`,
      payload: msg,
    });
    if (!inserted) {
      return { status: "ignored", reason: "duplicate_command" };
    }

    if (msg.action === "display_alert" || msg.action === "escalate_alert" || msg.action === "clear_alert") {
      const existing = this.db.prepare("SELECT revision, acked FROM incidents WHERE event_id = ?").get(msg.event_id);
      if (!existing || msg.revision > existing.revision) {
        const nextState =
          msg.action === "clear_alert"
            ? "normal"
            : msg.params?.level || (msg.action === "escalate_alert" ? "warning_1_escalated" : "warning_1");
        const classification = msg.params?.classification || "unknown";
        const deadline = msg.params?.ack_deadline_mono_ms ?? null;
        this.db
          .prepare(`
            INSERT INTO incidents (event_id, revision, state, classification, acked, ack_deadline_mono_ms, updated_mono_ms, updated_utc)
            VALUES (?, ?, ?, ?, ?, ?, ?, ?)
            ON CONFLICT(event_id) DO UPDATE SET
              revision = excluded.revision,
              state = excluded.state,
              classification = excluded.classification,
              ack_deadline_mono_ms = excluded.ack_deadline_mono_ms,
              updated_mono_ms = excluded.updated_mono_ms,
              updated_utc = excluded.updated_utc
          `)
          .run(
            msg.event_id,
            msg.revision,
            nextState,
            classification,
            existing ? existing.acked : 0,
            deadline,
            msg.issued_mono_ms,
            msg.issued_utc
          );
      }
    }

    const expired = nowMonoMs > msg.expires_mono_ms;
    return { status: expired ? "recorded_expired" : "accepted", expired };
  }

  _ingestReceipt(msg) {
    const inserted = this._insertEvent({
      dedupeKey: `rcpt:${msg.receipt_id}`,
      kind: msg.kind,
      entityId: msg.device_id,
      eventId: msg.event_id,
      revision: msg.revision,
      monoMs: msg.applied_mono_ms,
      utc: msg.sent_utc,
      summary: `receipt ${msg.stage} from ${msg.device_id} (${msg.reason})`,
      payload: msg,
    });
    return inserted ? { status: "accepted" } : { status: "ignored", reason: "duplicate_receipt" };
  }

  _ingestAck(msg) {
    const inserted = this._insertEvent({
      dedupeKey: `ack:${msg.event_id}:${msg.device_id}:${msg.boot_id}:${msg.seq}`,
      kind: msg.kind,
      entityId: msg.entity_id,
      eventId: msg.event_id,
      revision: msg.revision,
      monoMs: msg.acked_mono_ms,
      utc: msg.acked_utc,
      summary: `acknowledged event ${msg.event_id} on ${msg.entity_id}`,
      payload: msg,
    });
    if (!inserted) {
      return { status: "ignored", reason: "duplicate_ack" };
    }
    this.db
      .prepare("UPDATE incidents SET acked = 1, updated_mono_ms = ?, updated_utc = ? WHERE event_id = ?")
      .run(msg.acked_mono_ms, msg.acked_utc, msg.event_id);
    return { status: "accepted" };
  }

  _ingestSnapshot(msg) {
    const prevBoot = this._getMeta("qnx_boot_id");
    const prevSeq = Number(this._getMeta("snapshot_seq") || "0");
    if (prevBoot === msg.qnx_boot_id && msg.snapshot_seq <= prevSeq) {
      return { status: "ignored", reason: "duplicate_or_older_snapshot" };
    }

    this._setMeta("qnx_boot_id", msg.qnx_boot_id);
    this._setMeta("snapshot_seq", msg.snapshot_seq);
    this._setMeta("outbox_watermark", msg.outbox_watermark);
    this._setMeta("last_snapshot_mono_ms", msg.captured_mono_ms);
    this._setMeta("suppress_obsolete_urgent", msg.suppress_obsolete_urgent ? "true" : "false");
    if (msg.outdoor_context) {
      this._setMeta("snapshot_outdoor_json", JSON.stringify(msg.outdoor_context));
    }

    const inc = msg.active_incident;
    if (inc && typeof inc.event_id === "number" && inc.event_id > 0) {
      this.db
        .prepare(`
          INSERT INTO incidents (event_id, revision, state, classification, acked, ack_deadline_mono_ms, updated_mono_ms, updated_utc)
          VALUES (?, ?, ?, ?, ?, NULL, ?, ?)
          ON CONFLICT(event_id) DO UPDATE SET
            revision = CASE WHEN excluded.revision >= incidents.revision THEN excluded.revision ELSE incidents.revision END,
            state = CASE WHEN excluded.revision >= incidents.revision THEN excluded.state ELSE incidents.state END,
            classification = CASE WHEN excluded.revision >= incidents.revision THEN excluded.classification ELSE incidents.classification END,
            acked = CASE WHEN excluded.acked = 1 THEN 1 ELSE incidents.acked END,
            updated_mono_ms = excluded.updated_mono_ms,
            updated_utc = excluded.updated_utc
        `)
        .run(
          inc.event_id,
          inc.revision,
          inc.state,
          inc.classification,
          inc.acked ? 1 : 0,
          msg.captured_mono_ms,
          msg.captured_utc
        );
    }

    this._insertEvent({
      dedupeKey: `snap:${msg.qnx_boot_id}:${msg.snapshot_seq}`,
      kind: msg.kind,
      eventId: inc?.event_id ?? null,
      revision: inc?.revision ?? null,
      monoMs: msg.captured_mono_ms,
      utc: msg.captured_utc,
      summary: `reconciled snapshot seq ${msg.snapshot_seq} (watermark ${msg.outbox_watermark}, suppress_obsolete_urgent=${msg.suppress_obsolete_urgent})`,
      payload: msg,
    });

    return {
      status: "reconciled",
      suppress_obsolete_urgent: msg.suppress_obsolete_urgent === true,
      outbox_watermark: msg.outbox_watermark,
    };
  }

  _evalFreshness(row, nowMonoMs) {
    if (!row) {
      return "missing";
    }
    if (row.quality === "unavailable") {
      return row.location_scope === "outdoor" ? "stale" : "unavailable";
    }
    if (nowMonoMs - row.observed_mono_ms > row.freshness_ttl_ms) {
      return row.location_scope === "outdoor" ? "stale" : "unavailable";
    }
    return "fresh";
  }

  getDeviceInventory(nowMonoMs = Date.now()) {
    const devs = this.db.prepare("SELECT * FROM devices ORDER BY entity_id ASC").all();
    const sensors = new Map(
      this.db.prepare("SELECT * FROM sensor_latest").all().map((r) => [r.entity_id, r])
    );

    return devs.map((d) => {
      const s = sensors.get(d.entity_id);
      const freshness = s ? this._evalFreshness(s, nowMonoMs) : d.locality === "wan" ? "missing" : "unknown";
      return {
        entity_id: d.entity_id,
        device_id: d.device_id,
        capability: d.capability,
        locality: d.locality,
        required_for_local_control: Boolean(d.required_for_local_control),
        demo_scope: d.demo_scope,
        permission_basis: d.permission_basis,
        freshness,
        last_readings: s ? JSON.parse(s.readings_json) : null,
        last_observed_utc: s ? s.observed_utc : null,
      };
    });
  }

  getRoomState(nowMonoMs = Date.now()) {
    const rows = this.db.prepare("SELECT * FROM sensor_latest ORDER BY entity_id ASC").all();
    const indoor = [];
    let outdoorRow = null;
    for (const r of rows) {
      const freshness = this._evalFreshness(r, nowMonoMs);
      const item = {
        entity_id: r.entity_id,
        device_id: r.device_id,
        locality: r.locality,
        freshness,
        counts_as_cooling: false,
        readings: JSON.parse(r.readings_json),
        units: JSON.parse(r.units_json),
        observed_mono_ms: r.observed_mono_ms,
        observed_utc: r.observed_utc,
      };
      if (r.location_scope === "outdoor") {
        outdoorRow = item;
      } else {
        indoor.push(item);
      }
    }

    let outdoor;
    if (outdoorRow) {
      outdoor = {
        ...outdoorRow,
        status: outdoorRow.freshness === "fresh" ? "fresh" : "stale",
        counts_as_cooling: false,
      };
    } else {
      const snapOutRaw = this._getMeta("snapshot_outdoor_json");
      const snapOut = snapOutRaw ? JSON.parse(snapOutRaw) : null;
      outdoor = snapOut
        ? {
            entity_id: snapOut.entity_id || "outdoor.halifax.robieandnorth",
            locality: snapOut.locality || "wan",
            status: snapOut.status || "missing",
            counts_as_cooling: false,
            readings: typeof snapOut.temp_c === "number" ? { temp_c: snapOut.temp_c } : null,
            observed_mono_ms: snapOut.last_observed_mono_ms ?? null,
          }
        : {
            entity_id: "outdoor.halifax.robieandnorth",
            locality: "wan",
            status: "missing",
            counts_as_cooling: false,
            readings: null,
            observed_utc: null,
          };
    }

    const incidentRow = this.db.prepare("SELECT * FROM incidents ORDER BY event_id DESC LIMIT 1").get();
    const freshIndoorTemp = indoor.find((i) => i.freshness === "fresh" && typeof i.readings?.temp_c === "number")
      ?.readings.temp_c;

    let derivedClassification = "unknown";
    if (outdoor.status === "fresh" && typeof outdoor.readings?.temp_c === "number" && typeof freshIndoorTemp === "number") {
      derivedClassification =
        freshIndoorTemp - outdoor.readings.temp_c >= this.outdoorMarginC ? "room_incident" : "weather";
    }

    const activeIncident = incidentRow
      ? {
          event_id: incidentRow.event_id,
          revision: incidentRow.revision,
          state: incidentRow.state,
          classification: incidentRow.classification,
          acked: Boolean(incidentRow.acked),
          ack_deadline_mono_ms: incidentRow.ack_deadline_mono_ms,
          updated_utc: incidentRow.updated_utc,
        }
      : null;

    return {
      authority: "qnx",
      indoor_sensors: indoor,
      outdoor_context: outdoor,
      heat_classification: activeIncident ? activeIncident.classification : derivedClassification,
      active_incident: activeIncident,
      reconcile: {
        qnx_boot_id: this._getMeta("qnx_boot_id"),
        snapshot_seq: Number(this._getMeta("snapshot_seq") || "0"),
        outbox_watermark: Number(this._getMeta("outbox_watermark") || "0"),
      },
    };
  }

  getEventHistory({ eventId = null, kind = null, limit = 50 } = {}) {
    const clauses = [];
    const params = [];
    if (eventId !== null && eventId !== undefined) {
      clauses.push("event_id = ?");
      params.push(Number(eventId));
    }
    if (kind) {
      clauses.push("kind = ?");
      params.push(String(kind));
    }
    const where = clauses.length ? `WHERE ${clauses.join(" AND ")}` : "";
    params.push(Math.max(1, Math.min(200, Number(limit) || 50)));
    const rows = this.db
      .prepare(`SELECT id, kind, entity_id, event_id, revision, mono_ms, utc, summary FROM events ${where} ORDER BY mono_ms ASC, id ASC LIMIT ?`)
      .all(...params);
    return rows;
  }

  explainRoom(nowMonoMs = Date.now(), limit = 25) {
    const state = this.getRoomState(nowMonoMs);
    const timeline = this.getEventHistory({ limit });
    return {
      question: "What happened in that room?",
      grounded: true,
      state,
      timeline,
    };
  }
}
