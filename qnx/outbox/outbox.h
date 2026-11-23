#ifndef CLAWX_OUTBOX_H
#define CLAWX_OUTBOX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "clawx_engine.h"

#define CLAWX_OUTBOX_MAX_ENTRIES   64
#define CLAWX_OUTBOX_MAX_MSG_BYTES 2048
#define CLAWX_OUTBOX_DEFAULT_MAX_DISK_BYTES (128U * 1024U)

typedef enum {
    CLAWX_OUTBOX_OK = 0,
    CLAWX_OUTBOX_ERR_ARG = 1,
    CLAWX_OUTBOX_ERR_FULL = 2,
    CLAWX_OUTBOX_ERR_IO = 3,
    CLAWX_OUTBOX_ERR_CORRUPT = 4,
    CLAWX_OUTBOX_ERR_HTTP = 5
} clawx_outbox_status_t;

typedef struct {
    uint64_t seq;
    uint32_t event_id;
    uint32_t revision;
    bool     urgent;
    bool     obsolete_suppressed;
    bool     durable;
    bool     delivered;
    uint16_t payload_len;
    char     payload[CLAWX_OUTBOX_MAX_MSG_BYTES + 1];
} clawx_outbox_entry_t;

typedef struct {
    char                   qnx_boot_id[CLAWX_BOOT_ID_MAX];
    uint32_t               event_id;
    uint32_t               revision;
    clawx_state_t          state;
    clawx_classification_t classification;
    bool                   acked;
    bool                   escalated;
    uint64_t               outbox_watermark;
    uint64_t               snapshot_seq;
} clawx_lifecycle_checkpoint_t;

typedef struct {
    char                   storage_dir[256];
    char                   qnx_boot_id[CLAWX_BOOT_ID_MAX];
    size_t                 max_disk_bytes;

    /* Separate tracking of enqueued vs fsync-durable vs HTTP-delivered watermarks. */
    uint64_t               next_seq;
    uint64_t               enqueued_seq;
    uint64_t               durable_seq;
    uint64_t               delivered_seq;
    uint64_t               snapshot_seq;

    uint32_t               dropped_non_urgent;
    uint32_t               dropped_urgent;
    uint32_t               dropped_permanent_4xx;
    uint32_t               storage_full_errors;
    uint32_t               suppressed_obsolete_count;
    bool                   need_reconnect_snapshot;

    clawx_outbox_entry_t   entries[CLAWX_OUTBOX_MAX_ENTRIES];
    size_t                 count;
} clawx_outbox_t;

typedef struct {
    const char *peer_id; /* "qnx.orchestrator" */
    const char *key_id;
    const char *secret;
} clawx_outbox_signer_t;

void clawx_outbox_init(
    clawx_outbox_t *ob,
    const char *storage_dir,
    const char *qnx_boot_id,
    size_t max_disk_bytes
);

/* Restores durable checkpoint & queued outbox entries from storage_dir (qnx6 partition).
 * Restores engine lifecycle identity (event_id, revision, state, acked, escalated) on restart. */
clawx_outbox_status_t clawx_outbox_load(
    clawx_outbox_t *ob,
    clawx_engine_t *eng,
    clawx_lifecycle_checkpoint_t *cp_out
);

/* Non-blocking O(1) memory-only enqueue called from the rule path (never blocks on disk/network).
 * Under a full ring, evicts oldest obsolete/non-urgent entry first (incrementing dropped_* counters),
 * preserves active urgent alerts, and returns CLAWX_OUTBOX_OK once enqueued. */
clawx_outbox_status_t clawx_outbox_enqueue(
    clawx_outbox_t *ob,
    uint32_t event_id,
    uint32_t revision,
    bool urgent,
    const char *payload,
    size_t payload_len,
    uint64_t *assigned_seq_out
);

/* Background low-priority durability flush: writes outbox.bin BEFORE state.bin atomically
 * (tmp -> fsync -> rename) so state.bin never advances past unpersisted outbox entries.
 * Advances durable_seq ONLY after both fsync + rename succeed; enforces max_disk_bytes. */
clawx_outbox_status_t clawx_outbox_sync_disk(
    clawx_outbox_t *ob,
    const clawx_engine_t *eng
);

/* Suppresses queued urgent entries for recovered, superseded, or older-revision incidents. */
size_t clawx_outbox_suppress_obsolete(
    clawx_outbox_t *ob,
    uint32_t current_event_id,
    uint32_t current_revision,
    clawx_state_t current_state
);

/* Formats a canonical protocol/v1 actuator_command (action: "escalate_upstream") signed with HMAC-SHA256. */
int clawx_outbox_format_escalation_cmd(
    char *buf,
    size_t buf_cap,
    const clawx_outbox_signer_t *signer,
    const clawx_action_t *action,
    uint64_t now_mono_ms,
    const char *utc_iso,
    const char *expires_utc_iso
);

/* Formats a canonical protocol/v1 state_snapshot JSON frame signed with HMAC-SHA256. */
int clawx_outbox_format_snapshot(
    char *buf,
    size_t buf_cap,
    clawx_outbox_t *ob,
    const clawx_outbox_signer_t *signer,
    const clawx_engine_t *eng,
    const char *indoor_entity_id,
    const char *outdoor_entity_id,
    uint64_t now_mono_ms,
    const char *utc_iso
);

/* Flushes reconnect snapshot (if needed) and pending non-obsolete events to OpenClaw adapter
 * over bounded non-blocking HTTP POST /ingest. Never blocks rule evaluation. */
clawx_outbox_status_t clawx_outbox_flush_http(
    clawx_outbox_t *ob,
    const clawx_outbox_signer_t *signer,
    const clawx_engine_t *eng,
    const char *adapter_ip,
    uint16_t adapter_port,
    const char *indoor_entity_id,
    const char *outdoor_entity_id,
    uint64_t now_mono_ms,
    const char *utc_iso,
    uint32_t timeout_ms,
    size_t *delivered_count_out
);

/* Bounded non-blocking HTTP POST helper (used by io_worker for live telemetry forwarding). */
int clawx_outbox_post_json(
    const char *adapter_ip,
    uint16_t adapter_port,
    const char *path,
    const char *body,
    size_t body_len,
    uint32_t timeout_ms
);

#endif
