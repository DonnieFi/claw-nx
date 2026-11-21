#ifndef CLAWX_LIGHT_ADAPTER_H
#define CLAWX_LIGHT_ADAPTER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "clawx_engine.h"

#define CLAWX_LIGHT_MAX_MSG_BYTES 2048

typedef enum {
    CLAWX_LIGHT_BACKEND_HUE = 0,
    CLAWX_LIGHT_BACKEND_HA_LOCAL = 1
} clawx_light_backend_t;

typedef enum {
    CLAWX_LIGHT_OK = 0,
    CLAWX_LIGHT_ERR_CONFIG = 1,
    CLAWX_LIGHT_ERR_CONNECT = 2,
    CLAWX_LIGHT_ERR_TIMEOUT = 3,
    CLAWX_LIGHT_ERR_HTTP = 4,
    CLAWX_LIGHT_ERR_API = 5
} clawx_light_status_t;

typedef struct {
    clawx_light_backend_t backend;
    const char           *host_ip;    /* Local LAN IPv4 of Hue Bridge or local HA hub */
    uint16_t              port;       /* 80 for Hue Bridge, 8123 for local HA */
    const char           *target_id;  /* Hue light number (e.g. "3") or HA entity (e.g. "light.penny_lamp") */
    const char           *auth_token; /* Hue username or local HA long-lived token (env only, never logged) */
    uint32_t              timeout_ms; /* Bounded total monotonic timeout per attempt (100..5000 ms) */
    uint32_t              max_retries;/* Bounded retries on transient failure (0..3) */
    uint32_t              backoff_ms; /* Retry backoff delay (0..500 ms) */

    /* protocol/v1 receipt signer identity (light.office.1) */
    const char           *peer_id;
    const char           *key_id;
    const char           *hmac_secret;
} clawx_light_config_t;

typedef struct {
    bool     online;
    uint32_t consecutive_failures;
    uint32_t total_applied;
    uint32_t total_rejected;
    uint32_t receipt_seq;
} clawx_light_state_t;

typedef struct {
    clawx_light_status_t status;
    int                  http_status;
    uint32_t             attempts;
    char                 stage[16];  /* "applied" or "rejected" */
    char                 reason[64];
} clawx_light_result_t;

void clawx_light_state_init(clawx_light_state_t *st);

/* Executes a bounded local-LAN HTTP actuation for a clawx_action_t without OpenClaw or WAN,
 * updating st (online/disconnected tracking) and writing an optional signed protocol/v1
 * command_receipt JSON frame to receipt_buf. */
clawx_light_status_t clawx_light_apply_action(
    const clawx_light_config_t *cfg,
    clawx_light_state_t *st,
    const clawx_action_t *action,
    const char *command_id,
    uint64_t now_mono_ms,
    const char *utc_iso,
    clawx_light_result_t *res_out,
    char *receipt_buf,
    size_t receipt_cap
);

#endif
