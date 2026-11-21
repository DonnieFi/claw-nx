#ifndef CLAWX_SENSOR_INGRESS_H
#define CLAWX_SENSOR_INGRESS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "clawx_engine.h"

#define CLAWX_MAX_MSG_BYTES 2048

typedef enum {
    CLAWX_INGRESS_OK = 0,
    CLAWX_INGRESS_ERR_SIZE = 1,
    CLAWX_INGRESS_ERR_PARSE = 2,
    CLAWX_INGRESS_ERR_AUTH = 3,
    CLAWX_INGRESS_ERR_ENTITY = 4
} clawx_ingress_status_t;

typedef struct {
    const char *peer_id;
    const char *entity_id;
    const char *key_id;
    const char *secret;
} clawx_peer_auth_t;

typedef struct {
    clawx_obs_t obs;
    uint64_t    sent_mono_ms;
    bool        is_outdoor;
    int32_t     humidity_mpct;
} clawx_parsed_obs_t;

/* Parses a compact canonical protocol/v1 sensor_observation frame, verifies peer/entity
 * binding and constant-time HMAC-SHA256, and fills out->obs. */
clawx_ingress_status_t clawx_parse_and_verify_obs(
    const char *frame,
    size_t frame_len,
    const clawx_peer_auth_t *auth,
    clawx_parsed_obs_t *out
);

/* Translates sender monotonic age (sent_mono_ms - observed_mono_ms) into QNX local
 * CLOCK_MONOTONIC domain at now_ms and feeds eng. */
void clawx_ingress_apply_obs(
    clawx_engine_t *eng,
    const clawx_parsed_obs_t *parsed,
    uint64_t now_ms,
    clawx_output_t *out
);

/* Checks indoor staleness against local monotonic now_ms without spurious drops. */
void clawx_ingress_check_stale(
    clawx_engine_t *eng,
    uint64_t now_ms,
    clawx_output_t *out
);

/* Formats a compact canonical protocol/v1 sensor_observation JSON frame signed with HMAC-SHA256. */
int clawx_format_signed_obs(
    char *buf,
    size_t buf_cap,
    const clawx_peer_auth_t *auth,
    const char *boot_id,
    uint32_t seq,
    uint64_t observed_mono_ms,
    const char *utc_iso,
    uint64_t freshness_ttl_ms,
    int32_t temp_mc,
    int32_t humidity_pct
);

/* Opens and binds a local UDP socket (io-sock on QNX, POSIX sockets on Linux). */
int clawx_udp_bind(const char *bind_ip, uint16_t port, uint16_t *bound_port_out);

/* Bounded poll() wait for one UDP observation packet; triggers stale timer on silence. */
int clawx_udp_poll_step(
    int sock_fd,
    int timeout_ms,
    const clawx_peer_auth_t *auth,
    clawx_engine_t *eng,
    uint64_t now_ms,
    clawx_output_t *out,
    clawx_ingress_status_t *status_out
);

#endif
