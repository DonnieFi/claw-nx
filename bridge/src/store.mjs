import { DatabaseSync } from "node:sqlite";
import { expandHome, verifyMessage } from "./auth.mjs";

const DEFAULT_OUTDOOR_TTL_MS = 600000;
const DEFAULT_MAX_EVENTS = 5000;

function isValidMono(v) {
  return Number.isInteger(v) && v >= 0;
}

export class AdapterStore {
  constructor({ dbPath = ":memory:", keyring = null, maxEvents = DEFAULT_MAX_EVENTS, wallNowMs = () => Date.now() } = {}) {
    this.dbPath = dbPath === ":memory:" ? ":memory:" : expandHome(dbPath);
    this.keyring = keyring;
    this.maxEvents = Math.max(100, Number(maxEvents) || DEFAULT_MAX_EVENTS);
    this.wallNowMs = wallNowMs;
    this.db = new DatabaseSync(this.dbPath);
    if (this.dbPath !== ":memory:") {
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
        received_epoch_ms INTEGER NOT NULL,
        pre_ingest_age_ms INTEGER NOT NULL DEFAULT 0,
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
        ack_deadline_epoch_ms INTEGER,
        updated_mono_ms INTEGER NOT NULL,
        updated_utc TEXT NOT NULL
      );

      CREATE TABLE IF NOT EXISTS pending_acks (
        event_id INTEGER PRIMARY KEY,
        acked_mono_ms INTEGER NOT NULL,
        acked_utc TEXT NOT NULL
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

      CREATE TABLE IF NOT EXISTS escalation_dispatches (
        dedupe_key TEXT PRIMARY KEY,
        event_id INTEGER NOT NULL,
        revision INTEGER NOT NULL,
        level TEXT NOT NULL,
        recorded_epoch_ms INTEGER NOT NULL
      );
    `);
  }

  close() {
    this.db.close();
  }

  _tx(fn) {
    this.db.exec("BEGIN IMMEDIATE");
    try {
      const result = fn();
      this.db.exec("COMMIT");
      return result;
    } catch (err) {
      try {
        this.db.exec("ROLLBACK");
      } catch {
        /* ignore rollback failure */
      }
      throw err;
    }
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

  getCurrentBootId() {
    return this._getMeta("qnx_boot_id") || "default";
  }

  getLampActiveByEscalation() {
    return this._getMeta("lamp_active_by_escalation") === "true";
  }

  setLampActiveByEscalation(active) {
    this._setMeta("lamp_active_by_escalation", active ? "true" : "false");
  }

  hasEscalationDispatched(dedupeKey) {
    const row = this.db
      .prepare("SELECT 1 AS hit FROM escalation_dispatches WHERE dedupe_key = ?")
      .get(String(dedupeKey));
    return Boolean(row);
  }

  recordEscalationDispatched({ dedupeKey, eventId, revision, level }) {
    const res = this.db
      .prepare(`
        INSERT OR IGNORE INTO escalation_dispatches
          (dedupe_key, event_id, revision, level, recorded_epoch_ms)
        VALUES (?, ?, ?, ?, ?)
      `)
      .run(String(dedupeKey), Number(eventId) || 0, Number(revision) || 0, String(level || ""), this.wallNowMs());
    if (res.changes > 0) {
      this.db
        .prepare(`
          DELETE FROM escalation_dispatches
          WHERE dedupe_key IN (
            SELECT dedupe_key FROM escalation_dispatches
            ORDER BY recorded_epoch_ms DESC
            LIMIT -1 OFFSET 1000
          )
        `)
        .run();
    }
    return res.changes > 0;
  }

  _insertEvent({ dedupeKey, kind, entityId = null, eventId = null, revision = null, monoMs, utc, summary, payload }) {
    const res = this.db
      .prepare(`
        INSERT OR IGNORE INTO events
          (dedupe_key, kind, entity_id, event_id, revision, mono_ms, utc, summary, payload_json)
        VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)
      `)
      .run(dedupeKey, kind, entityId, eventId, revision, monoMs, utc, summary, JSON.stringify(payload));
    if (res.changes > 0) {
      /* Bounded retention policy: drop oldest rows once event history exceeds maxEvents. */
      this.db
        .prepare("DELETE FROM events WHERE id <= (SELECT MAX(id) - ? FROM events)")
        .run(this.maxEvents);
    }
    return res.changes > 0;
  }

  ingest(message, nowMonoMs = null) {
    if (nowMonoMs !== null && !isValidMono(nowMonoMs)) {
      return { status: "rejected", reason: "invalid_now_mono_ms" };
    }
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
    return this._tx(() => {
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
    });
  }

  _ingestObservation(msg, nowMonoMs) {
    const receivedEpochMs = this.wallNowMs();
    const preIngestAgeMs = Math.max(0, msg.sent_mono_ms - msg.observed_mono_ms);

    return this._tx(() => {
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
            (entity_id, device_id, location_scope, locality, boot_id, last_seq, observed_mono_ms, observed_utc, received_epoch_ms, pre_ingest_age_ms, freshness_ttl_ms, quality, readings_json, units_json)
          VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
          ON CONFLICT(entity_id) DO UPDATE SET
            device_id = excluded.device_id,
            location_scope = excluded.location_scope,
            locality = excluded.locality,
            boot_id = excluded.boot_id,
            last_seq = excluded.last_seq,
            observed_mono_ms = excluded.observed_mono_ms,
            observed_utc = excluded.observed_utc,
            received_epoch_ms = excluded.received_epoch_ms,
            pre_ingest_age_ms = excluded.pre_ingest_age_ms,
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
          receivedEpochMs,
          preIngestAgeMs,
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

      const ageMs = nowMonoMs !== null ? Math.max(0, nowMonoMs - msg.observed_mono_ms) : preIngestAgeMs;
      const stale = msg.quality === "unavailable" || ageMs > msg.freshness_ttl_ms;
      return {
        status: rebootDetected ? "accepted_after_reboot" : stale ? "stale" : "accepted",
        freshness: stale ? (msg.location_scope === "outdoor" ? "stale" : "unavailable") : "fresh",
      };
    });
  }

  _ingestCommand(msg, nowMonoMs) {
    const receivedEpochMs = this.wallNowMs();
    /* When virtual nowMonoMs is omitted, evaluate expiry against expires_utc rather than comparing Unix ms to QNX uptime ms. */
    const parsedExpUtc = Date.parse(msg.expires_utc);
    const expired =
      nowMonoMs !== null
        ? nowMonoMs > msg.expires_mono_ms
        : !Number.isFinite(parsedExpUtc) || receivedEpochMs > parsedExpUtc;

    return this._tx(() => {
      const bootGen = this._getMeta("qnx_boot_gen") || "0";
      const inserted = this._insertEvent({
        dedupeKey: `cmd:${bootGen}:${msg.idempotency_key}`,
        kind: msg.kind,
        entityId: msg.target_entity_id,
        eventId: msg.event_id,
        revision: msg.revision,
        monoMs: msg.issued_mono_ms,
        utc: msg.issued_utc,
        summary: `${msg.action} -> ${msg.target_entity_id} (event ${msg.event_id} rev ${msg.revision})${expired ? " [expired]" : ""}`,
        payload: msg,
      });
      if (!inserted) {
        return { status: "ignored", reason: "duplicate_command" };
      }

      /* Never mutate authoritative incidents from expired/obsolete urgent commands. */
      if (expired) {
        return { status: "recorded_expired", expired: true };
      }

      // A reconnect can report recovery before we have ever seen the incident.
      // Preserve the per-boot floor independently of the bounded history table.
      const recovered = Number(this._getMeta("recovered_through") || 0);
      if (recovered > 0 && msg.event_id <= recovered) {
        return { status: "ignored", reason: "recovered_incident" };
      }
      const isEscalationAction = typeof msg.action === "string" && msg.action.startsWith("escalate");
      if (msg.action === "display_alert" || isEscalationAction || msg.action === "clear_alert") {
        const existing = this.db.prepare("SELECT revision, acked FROM incidents WHERE event_id = ?").get(msg.event_id);
        if (existing && msg.revision < existing.revision) {
          return { status: "ignored", reason: "stale_revision" };
        }
        const pendingAck = this.db.prepare("SELECT event_id FROM pending_acks WHERE event_id = ?").get(msg.event_id);
        if (!existing || msg.revision > existing.revision) {
          const nextState =
            msg.action === "clear_alert"
              ? "normal"
              : msg.params?.level || (isEscalationAction ? "warning_1_escalated" : "warning_1");
          const classification = msg.action === "clear_alert" ? "none" : msg.params?.classification || "unknown";
          const deadlineMono = msg.action === "clear_alert" ? null : (msg.params?.ack_deadline_mono_ms ?? null);
          const deadlineEpoch =
            deadlineMono !== null
              ? receivedEpochMs + Math.max(0, deadlineMono - msg.sent_mono_ms)
              : null;
          const isAcked = existing?.acked || pendingAck ? 1 : 0;

          this.db
            .prepare(`
              INSERT INTO incidents
                (event_id, revision, state, classification, acked, ack_deadline_mono_ms, ack_deadline_epoch_ms, updated_mono_ms, updated_utc)
              VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)
              ON CONFLICT(event_id) DO UPDATE SET
                revision = excluded.revision,
                state = excluded.state,
                classification = excluded.classification,
                acked = CASE WHEN excluded.acked = 1 THEN 1 ELSE incidents.acked END,
                ack_deadline_mono_ms = excluded.ack_deadline_mono_ms,
                ack_deadline_epoch_ms = excluded.ack_deadline_epoch_ms,
                updated_mono_ms = excluded.updated_mono_ms,
                updated_utc = excluded.updated_utc
            `)
            .run(
              msg.event_id,
              msg.revision,
              nextState,
              classification,
              isAcked,
              deadlineMono,
              deadlineEpoch,
              msg.issued_mono_ms,
              msg.issued_utc
            );
          if (pendingAck) {
            this.db.prepare("DELETE FROM pending_acks WHERE event_id = ?").run(msg.event_id);
          }
        }
      }

      return { status: "accepted", expired: false };
    });
  }

  _ingestReceipt(msg) {
    const inserted = this._insertEvent({
      dedupeKey: `rcpt:${msg.device_id}:${msg.receipt_id}`,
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
    return this._tx(() => {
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
      const res = this.db
        .prepare("UPDATE incidents SET acked = 1, updated_mono_ms = ?, updated_utc = ? WHERE event_id = ?")
        .run(msg.acked_mono_ms, msg.acked_utc, msg.event_id);
      if (res.changes === 0) {
        /* Preserve out-of-order ack until the incident's display_alert or snapshot arrives. */
        this.db
          .prepare("INSERT INTO pending_acks(event_id, acked_mono_ms, acked_utc) VALUES (?, ?, ?) ON CONFLICT(event_id) DO NOTHING")
          .run(msg.event_id, msg.acked_mono_ms, msg.acked_utc);
      }
      return { status: "accepted" };
    });
  }

  _ingestSnapshot(msg) {
    const receivedEpochMs = this.wallNowMs();
    return this._tx(() => {
      const prevBoot = this._getMeta("qnx_boot_id");
      const prevSeq = Number(this._getMeta("snapshot_seq") || "0");
      if (prevBoot === msg.qnx_boot_id && msg.snapshot_seq <= prevSeq) {
        return { status: "ignored", reason: "duplicate_or_older_snapshot" };
      }
      const bootChanged = Boolean(prevBoot && prevBoot !== msg.qnx_boot_id);
      if (bootChanged && this._getMeta(`retired_boot:${msg.qnx_boot_id}`)) {
        return { status: "ignored", reason: "retired_boot" };
      }

      this._setMeta("qnx_boot_id", msg.qnx_boot_id);
      this._setMeta("snapshot_seq", msg.snapshot_seq);
      this._setMeta("outbox_watermark", msg.outbox_watermark);
      this._setMeta("last_snapshot_mono_ms", msg.captured_mono_ms);
      this._setMeta("last_snapshot_epoch_ms", receivedEpochMs);
      this._setMeta("suppress_obsolete_urgent", msg.suppress_obsolete_urgent ? "true" : "false");
      this._setMeta("snapshot_devices_json", JSON.stringify(msg.devices));
      this._setMeta(
        "snapshot_outdoor_json",
        JSON.stringify({
          ...msg.outdoor_context,
          captured_mono_ms: msg.captured_mono_ms,
          received_epoch_ms: receivedEpochMs,
        })
      );

      if (bootChanged) {
        /* A new QNX boot resets event_id/revision numbering; advance boot generation and clear
         * prior-boot incident rows so an old revision cannot shadow a fresh boot's event_id=1. */
        this._setMeta(`retired_boot:${prevBoot}`, "1");
        this._setMeta("recovered_through", 0);
        const nextGen = Number(this._getMeta("qnx_boot_gen") || "0") + 1;
        this._setMeta("qnx_boot_gen", nextGen);
        this.db.prepare("DELETE FROM incidents").run();
        this.db.prepare("DELETE FROM pending_acks").run();
      }

      const inc = msg.active_incident;
      if (!inc || inc.state === "normal" || !(typeof inc.event_id === "number" && inc.event_id > 0)) {
        const previous = Number(this._getMeta("recovered_through") || 0);
        const active = this.db.prepare("SELECT MAX(event_id) AS id FROM incidents").get();
        this._setMeta("recovered_through", Math.max(previous, active.id || 0,
          Number.isSafeInteger(inc?.event_id) ? inc.event_id : 0));
        /* Recovery snapshot clears any previously active incident projection. */
        this.db
          .prepare("UPDATE incidents SET state = 'normal', classification = 'none', ack_deadline_mono_ms = NULL, ack_deadline_epoch_ms = NULL, updated_mono_ms = ?, updated_utc = ? WHERE state != 'normal'")
          .run(msg.captured_mono_ms, msg.captured_utc);
      } else {
        const pendingAck = this.db.prepare("SELECT event_id FROM pending_acks WHERE event_id = ?").get(inc.event_id);
        const deadlineMono = inc.ack_deadline_mono_ms ?? null;
        const deadlineEpoch =
          deadlineMono !== null
            ? receivedEpochMs + Math.max(0, deadlineMono - msg.captured_mono_ms)
            : null;
        if (bootChanged) {
          this.db
            .prepare(`
              INSERT INTO incidents
                (event_id, revision, state, classification, acked, ack_deadline_mono_ms, ack_deadline_epoch_ms, updated_mono_ms, updated_utc)
              VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)
              ON CONFLICT(event_id) DO UPDATE SET
                revision = excluded.revision,
                state = excluded.state,
                classification = excluded.classification,
                acked = excluded.acked,
                ack_deadline_mono_ms = excluded.ack_deadline_mono_ms,
                ack_deadline_epoch_ms = excluded.ack_deadline_epoch_ms,
                updated_mono_ms = excluded.updated_mono_ms,
                updated_utc = excluded.updated_utc
            `)
            .run(
              inc.event_id,
              inc.revision,
              inc.state,
              inc.classification,
              inc.acked ? 1 : 0,
              deadlineMono,
              deadlineEpoch,
              msg.captured_mono_ms,
              msg.captured_utc
            );
        } else {
          this.db
            .prepare(`
              INSERT INTO incidents
                (event_id, revision, state, classification, acked, ack_deadline_mono_ms, ack_deadline_epoch_ms, updated_mono_ms, updated_utc)
              VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)
              ON CONFLICT(event_id) DO UPDATE SET
                revision = CASE WHEN excluded.revision >= incidents.revision THEN excluded.revision ELSE incidents.revision END,
                state = CASE WHEN excluded.revision >= incidents.revision THEN excluded.state ELSE incidents.state END,
                classification = CASE WHEN excluded.revision >= incidents.revision THEN excluded.classification ELSE incidents.classification END,
                acked = CASE WHEN excluded.acked = 1 THEN 1 ELSE incidents.acked END,
                ack_deadline_mono_ms = excluded.ack_deadline_mono_ms,
                ack_deadline_epoch_ms = excluded.ack_deadline_epoch_ms,
                updated_mono_ms = excluded.updated_mono_ms,
                updated_utc = excluded.updated_utc
            `)
            .run(
              inc.event_id,
              inc.revision,
              inc.state,
              inc.classification,
              inc.acked || pendingAck ? 1 : 0,
              deadlineMono,
              deadlineEpoch,
              msg.captured_mono_ms,
              msg.captured_utc
            );
        }
        if (pendingAck) {
          this.db.prepare("DELETE FROM pending_acks WHERE event_id = ?").run(inc.event_id);
        }
      }

      // Preserve what QNX reported at reconnect, even after the live projection clears.
      const outdoor = msg.outdoor_context;
      const temperature = outdoor.status === "fresh" && Number.isFinite(outdoor.temp_c)
        ? ` ${outdoor.temp_c} °C` : "";
      const ack = inc.state === "normal" ? "" : `, acked=${inc.acked}`;
      this._insertEvent({
        dedupeKey: `snap:${msg.qnx_boot_id}:${msg.snapshot_seq}`,
        kind: msg.kind,
        eventId: inc?.event_id ?? null,
        revision: inc?.revision ?? null,
        monoMs: msg.captured_mono_ms,
        utc: msg.captured_utc,
        summary: `reconciled snapshot seq ${msg.snapshot_seq} (watermark ${msg.outbox_watermark}, suppress_obsolete_urgent=${msg.suppress_obsolete_urgent}): ${inc.state}${ack}, outdoor at capture=${outdoor.status}${temperature}`,
        payload: msg,
      });

      return {
        status: "reconciled",
        suppress_obsolete_urgent: msg.suppress_obsolete_urgent === true,
        outbox_watermark: msg.outbox_watermark,
      };
    });
  }

  _computeAgeMs(row, nowMonoMs) {
    if (!row) {
      return null;
    }
    return nowMonoMs !== null
      ? Math.max(0, nowMonoMs - row.observed_mono_ms)
      : Math.max(0, this.wallNowMs() - row.received_epoch_ms) + (row.pre_ingest_age_ms || 0);
  }

  _evalFreshness(row, nowMonoMs) {
    if (!row) {
      return "missing";
    }
    if (row.quality === "unavailable") {
      return row.location_scope === "outdoor" ? "stale" : "unavailable";
    }
    const ageMs = this._computeAgeMs(row, nowMonoMs);
    if (ageMs > row.freshness_ttl_ms) {
      return row.location_scope === "outdoor" ? "stale" : "unavailable";
    }
    return "fresh";
  }

  getDeviceInventory(nowMonoMs = null) {
    const devs = this.db.prepare("SELECT * FROM devices ORDER BY entity_id ASC").all();
    const sensors = new Map(
      this.db.prepare("SELECT * FROM sensor_latest").all().map((r) => [r.entity_id, r])
    );

    return devs.map((d) => {
      const s = sensors.get(d.entity_id);
      const freshness = s ? this._evalFreshness(s, nowMonoMs) : d.locality === "wan" ? "missing" : "unknown";
      const ageMs = s ? this._computeAgeMs(s, nowMonoMs) : null;
      return {
        entity_id: d.entity_id,
        device_id: d.device_id,
        capability: d.capability,
        locality: d.locality,
        required_for_local_control: Boolean(d.required_for_local_control),
        demo_scope: d.demo_scope,
        permission_basis: d.permission_basis,
        freshness,
        boot_id: s ? s.boot_id : null,
        seq: s ? s.last_seq : null,
        age_ms: ageMs,
        age_seconds: ageMs !== null ? Math.round(ageMs / 100) / 10 : null,
        freshness_ttl_ms: s ? s.freshness_ttl_ms : null,
        last_readings: s ? JSON.parse(s.readings_json) : null,
        last_observed_utc: s ? s.observed_utc : null,
        last_received_utc: s ? new Date(s.received_epoch_ms).toISOString() : null,
      };
    });
  }

  getRoomState(nowMonoMs = null) {
    const rows = this.db.prepare("SELECT * FROM sensor_latest ORDER BY entity_id ASC").all();
    const indoor = [];
    const seenIndoor = new Set();
    let outdoorRow = null;
    const ageBasis = nowMonoMs !== null ? "virtual_monotonic" : "gateway_host_wall_elapsed_plus_pre_ingest_mono";

    for (const r of rows) {
      const freshness = this._evalFreshness(r, nowMonoMs);
      const ageMs = this._computeAgeMs(r, nowMonoMs);
      const item = {
        entity_id: r.entity_id,
        device_id: r.device_id,
        locality: r.locality,
        boot_id: r.boot_id,
        seq: r.last_seq,
        freshness,
        freshness_ttl_ms: r.freshness_ttl_ms,
        age_ms: ageMs,
        age_seconds: Math.round(ageMs / 100) / 10,
        age_basis: ageBasis,
        counts_as_cooling: false,
        readings: JSON.parse(r.readings_json),
        units: JSON.parse(r.units_json),
        observed_mono_ms: r.observed_mono_ms,
        observed_utc: r.observed_utc,
        received_utc: new Date(r.received_epoch_ms).toISOString(),
      };
      if (r.location_scope === "outdoor") {
        outdoorRow = item;
      } else {
        indoor.push(item);
        seenIndoor.add(r.entity_id);
      }
    }

    /* Reconcile snapshot device entries for rooms missing direct sensor_latest rows after empty-DB restart. */
    const snapDevsRaw = this._getMeta("snapshot_devices_json");
    if (snapDevsRaw) {
      const snapDevs = JSON.parse(snapDevsRaw);
      const snapEpoch = Number(this._getMeta("last_snapshot_epoch_ms") || "0");
      const snapCapturedMono = Number(this._getMeta("last_snapshot_mono_ms") || "0");
      for (const sd of snapDevs) {
        if (!sd.entity_id || seenIndoor.has(sd.entity_id)) {
          continue;
        }
        const ttl = Number(sd.freshness_ttl_ms || 30000);
        const obsMono = Number(sd.last_observed_mono_ms || 0);
        const ageMs =
          nowMonoMs !== null
            ? Math.max(0, nowMonoMs - obsMono)
            : Math.max(0, this.wallNowMs() - snapEpoch) + Math.max(0, snapCapturedMono - obsMono);
        indoor.push({
          entity_id: sd.entity_id,
          device_id: sd.device_id || sd.entity_id,
          locality: sd.locality || "local_lan",
          freshness: sd.freshness === "fresh" && ageMs <= ttl ? "fresh" : "unavailable",
          counts_as_cooling: false,
          readings: typeof sd.temp_c === "number" ? { temp_c: sd.temp_c } : {},
          units: typeof sd.temp_c === "number" ? { temp_c: "degC" } : {},
          observed_mono_ms: obsMono,
          observed_utc: null,
        });
      }
    }

    const snapOutRaw = this._getMeta("snapshot_outdoor_json");
    const snapOut = snapOutRaw ? JSON.parse(snapOutRaw) : null;
    const useSnapOut =
      snapOut &&
      (!outdoorRow || Number(snapOut.last_observed_mono_ms || 0) > outdoorRow.observed_mono_ms);

    let outdoor;
    if (!useSnapOut && outdoorRow) {
      outdoor = {
        ...outdoorRow,
        status: outdoorRow.freshness === "fresh" ? "fresh" : "stale",
        counts_as_cooling: false,
      };
    } else if (snapOut) {
      const ttl = Number(snapOut.freshness_ttl_ms || DEFAULT_OUTDOOR_TTL_MS);
      const obsMono = Number(snapOut.last_observed_mono_ms || 0);
      const ageMs =
        nowMonoMs !== null
          ? Math.max(0, nowMonoMs - obsMono)
          : Math.max(0, this.wallNowMs() - Number(snapOut.received_epoch_ms || 0)) +
            Math.max(0, Number(snapOut.captured_mono_ms || 0) - obsMono);
      const status = snapOut.status === "fresh" && ageMs > ttl ? "stale" : snapOut.status || "missing";
      outdoor = {
        entity_id: snapOut.entity_id || "outdoor.halifax.downtown",
        locality: snapOut.locality || "wan",
        status,
        counts_as_cooling: false,
        readings: typeof snapOut.temp_c === "number" ? { temp_c: snapOut.temp_c } : null,
        observed_mono_ms: obsMono || null,
        observed_utc: null,
      };
    } else {
      outdoor = {
        entity_id: "outdoor.halifax.downtown",
        locality: "wan",
        status: "missing",
        counts_as_cooling: false,
        readings: null,
        observed_utc: null,
      };
    }

    /* Only non-normal incidents are active; QNX owns alert classification (never synthesize room_incident on normal rooms). */
    const incidentRow = this.db
      .prepare("SELECT * FROM incidents WHERE state != 'normal' ORDER BY event_id DESC LIMIT 1")
      .get();

    let activeIncident = null;
    if (incidentRow) {
      let ackRemainingMs = null;
      if (incidentRow.acked) {
        ackRemainingMs = null;
      } else if (nowMonoMs !== null && incidentRow.ack_deadline_mono_ms !== null) {
        ackRemainingMs = Math.max(0, incidentRow.ack_deadline_mono_ms - nowMonoMs);
      } else if (nowMonoMs === null && incidentRow.ack_deadline_epoch_ms !== null) {
        ackRemainingMs = Math.max(0, incidentRow.ack_deadline_epoch_ms - this.wallNowMs());
      }
      activeIncident = {
        event_id: incidentRow.event_id,
        revision: incidentRow.revision,
        state: incidentRow.state,
        classification: incidentRow.classification,
        acked: Boolean(incidentRow.acked),
        ack_deadline_mono_ms: incidentRow.ack_deadline_mono_ms,
        ack_remaining_ms: ackRemainingMs,
        updated_utc: incidentRow.updated_utc,
      };
    }

    const latestReceipt = activeIncident
      ? this.db
          .prepare("SELECT entity_id, event_id, revision, summary, utc FROM events WHERE kind = 'command_receipt' AND event_id = ? ORDER BY id DESC LIMIT 1")
          .get(activeIncident.event_id)
      : null;
    const latestEscalation = activeIncident
      ? this.db
          .prepare("SELECT entity_id, event_id, revision, summary, utc FROM events WHERE kind = 'actuator_command' AND event_id = ? AND summary LIKE 'escalate%' ORDER BY id DESC LIMIT 1")
          .get(activeIncident.event_id)
      : null;

    return {
      authority: "qnx",
      server_utc: new Date(this.wallNowMs()).toISOString(),
      indoor_sensors: indoor,
      outdoor_context: outdoor,
      heat_classification: activeIncident ? activeIncident.classification : "none",
      active_incident: activeIncident,
      response_status: {
        local_receipt: latestReceipt || null,
        upstream_escalation: latestEscalation || null,
      },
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
    return this.db
      .prepare(
        `SELECT id, kind, entity_id, event_id, revision, mono_ms, utc, summary FROM events ${where} ORDER BY id DESC LIMIT ?`
      )
      .all(...params)
      .reverse(); // Ingest order survives QNX reboots; monotonic timestamps do not.
  }

  explainRoom(nowMonoMs = null, limit = 25) {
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
