#ifndef CLAWX_BUOY_BRIDGE_H
#define CLAWX_BUOY_BRIDGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "clawx_engine.h"

#define CLAWX_BUOY_MAX_MSG_BYTES 2048
#define CLAWX_MAX_BUOYS 4
#define CLAWX_RECEIPT_RING 8

typedef enum {
    CLAWX_BUOY_OK = 0,
    CLAWX_BUOY_ERR_SIZE = 1,
    CLAWX_BUOY_ERR_PARSE = 2,
    CLAWX_BUOY_ERR_AUTH = 3,
    CLAWX_BUOY_ERR_ENTITY = 4,
    CLAWX_BUOY_ERR_REPLAY = 5
} clawx_buoy_status_t;

typedef enum {
    CLAWX_BUOY_MSG_UNKNOWN = 0,
    CLAWX_BUOY_MSG_ACK = 1,
    CLAWX_BUOY_MSG_RECEIPT = 2
} clawx_buoy_msg_kind_t;

typedef struct {
    const char *peer_id;
    const char *entity_id;
    const char *key_id;
    const char *secret;
    const char *ip;
    uint16_t    port;

    /* Per-Buoy replay & delivery state (owned by coordinator). */
    bool        ack_seen;
    char        last_ack_boot_id[CLAWX_BOOT_ID_MAX];
    uint32_t    last_ack_seq;
    char        seen_receipt_ids[CLAWX_RECEIPT_RING][64];
    size_t      seen_receipt_next;
    uint32_t    sent_count;
    uint32_t    applied_count;
    uint32_t    last_applied_event_id;
    uint32_t    last_applied_revision;
} clawx_buoy_peer_t;

typedef struct {
    const char *peer_id; /* "qnx.orchestrator" */
    const char *key_id;
    const char *secret;
} clawx_qnx_signer_t;

typedef struct {
    clawx_qnx_signer_t signer;
    clawx_buoy_peer_t  buoys[CLAWX_MAX_BUOYS];
    size_t             buoy_count;
} clawx_buoy_hub_t;

typedef struct {
    clawx_buoy_msg_kind_t kind;
    size_t                buoy_index;
    uint32_t              event_id;
    uint32_t              revision;
    uint32_t              seq;
    uint64_t              mono_ms;
    char                  boot_id[CLAWX_BOOT_ID_MAX];
    char                  id[128];     /* ack_id or command_id */
    char                  receipt_id[64];
    char                  stage[16];   /* receipt stage: received/applied/rejected */
    char                  reason[64];
} clawx_buoy_inbound_t;

void clawx_buoy_hub_init(clawx_buoy_hub_t *hub, const clawx_qnx_signer_t *signer);

bool clawx_buoy_hub_add(
    clawx_buoy_hub_t *hub,
    const char *peer_id,
    const char *entity_id,
    const char *key_id,
    const char *secret,
    const char *ip,
    uint16_t port
);

/* Formats a compact canonical protocol/v1 actuator_command JSON frame signed by QNX. */
int clawx_buoy_format_cmd(
    char *buf,
    size_t buf_cap,
    const clawx_qnx_signer_t *signer,
    const clawx_buoy_peer_t *buoy,
    const clawx_action_t *action,
    uint64_t now_ms,
    const char *issued_utc,
    const char *expires_utc
);

/* Formats a compact canonical protocol/v1 ack_event JSON frame signed by a Buoy. */
int clawx_buoy_format_ack(
    char *buf,
    size_t buf_cap,
    const clawx_buoy_peer_t *buoy,
    const char *ack_id,
    uint32_t event_id,
    uint32_t revision,
    const char *boot_id,
    uint32_t seq,
    uint64_t acked_mono_ms,
    const char *utc_iso
);

/* Formats a compact canonical protocol/v1 command_receipt JSON frame signed by a Buoy. */
int clawx_buoy_format_receipt(
    char *buf,
    size_t buf_cap,
    const clawx_buoy_peer_t *buoy,
    const char *receipt_id,
    const char *command_id,
    uint32_t event_id,
    uint32_t revision,
    const char *stage,
    uint64_t applied_mono_ms,
    const char *utc_iso,
    const char *reason
);

/* Verifies a canonical QNX actuator_command frame (used by Buoy receivers & tests). */
bool clawx_buoy_verify_cmd(
    const char *frame,
    size_t frame_len,
    const clawx_qnx_signer_t *signer,
    const char *expected_device_id,
    const char *expected_entity_id
);

/* Parses and verifies an inbound Buoy ack_event or command_receipt against hub peers. */
clawx_buoy_status_t clawx_buoy_parse_inbound(
    clawx_buoy_hub_t *hub,
    const char *frame,
    size_t frame_len,
    clawx_buoy_inbound_t *out
);

/* Fans out all Buoy-targeted actions in engine output to every registered Buoy over UDP.
 * Returns number of UDP packets sent, or -1 on error. */
bool clawx_is_buoy_action(clawx_action_kind_t kind);

int clawx_buoy_dispatch_actions(
    int sock_fd,
    clawx_buoy_hub_t *hub,
    const clawx_output_t *actions,
    uint64_t now_ms,
    const char *utc_iso
);

/* Bounded poll() step for Buoy UDP receipts and ack_events; on valid ack_event, feeds
 * clawx_on_ack() and immediately fans out sync_ack to all registered Buoys. */
int clawx_buoy_poll_step(
    int sock_fd,
    int timeout_ms,
    clawx_buoy_hub_t *hub,
    clawx_engine_t *eng,
    uint64_t now_ms,
    const char *utc_iso,
    clawx_output_t *out,
    clawx_buoy_inbound_t *inbound_out,
    clawx_buoy_status_t *status_out
);

typedef struct {
    uint32_t event_id;
    uint32_t revision;
    uint64_t issued_mono_ms;
    uint64_t expires_mono_ms;
    char     expires_utc[32];
    char     text[168];
} clawx_personality_req_t;

/* Verifies and parses a signed OpenClaw display_personality actuator_command frame. */
bool clawx_buoy_parse_personality_cmd(
    const char *frame,
    size_t frame_len,
    const clawx_qnx_signer_t *openclaw_signer,
    clawx_personality_req_t *out
);

#endif
