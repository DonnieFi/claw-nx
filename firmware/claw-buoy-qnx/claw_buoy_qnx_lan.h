#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CLAW_BUOY_QNX_ACT_NONE = 0,
    CLAW_BUOY_QNX_ACT_DISPLAY_ALERT = 1,
    CLAW_BUOY_QNX_ACT_SYNC_ACK = 2,
    CLAW_BUOY_QNX_ACT_CLEAR_ALERT = 3,
    CLAW_BUOY_QNX_ACT_DISPLAY_UNAVAILABLE = 4,
    CLAW_BUOY_QNX_ACT_DISPLAY_PERSONALITY = 5
} claw_buoy_qnx_action_t;

typedef struct {
    claw_buoy_qnx_action_t action;
    uint32_t               event_id;
    uint32_t               revision;
    uint64_t               last_issued_mono_ms;        /* Sender QNX monotonic ms (for reboot detection) */
    uint64_t               last_rx_local_mono_ms;      /* ESP32 monotonic ms of last accepted command */
    char                   last_issued_utc[24];        /* Sender ISO-8601 UTC (guards delayed replays) */
    uint64_t               ack_remaining_ms;           /* Relative window derived from QNX command */
    uint64_t               local_ack_deadline_mono_ms; /* Translated to ESP32 esp_timer monotonic ms */
    bool                   acked;
    char                   level[24];          /* normal, unavailable, warning_1, warning_1_escalated, warning_2 */
    char                   classification[24]; /* none, room_incident, weather, unknown */
    char                   mascot[32];         /* dex_hot_default, dex_urgent_default, dex_quip */
    char                   text[164];          /* Bounded Dex personality line (display_personality) */
} claw_buoy_qnx_state_t;

typedef void (*claw_buoy_qnx_alert_cb_t)(const claw_buoy_qnx_state_t *state, void *user_ctx);

typedef struct {
    const char              *qnx_ip;
    uint16_t                 qnx_buoy_port;     /* QNX clawx_buoy_coord port (default 41235) */
    uint16_t                 qnx_ingress_port;  /* Optional QNX clawx_sensor_ingress port (default 41234) */
    uint16_t                 listen_port;       /* Local Buoy UDP listen port (default 41236) */
    const char              *qnx_peer_id;       /* "qnx.orchestrator" */
    const char              *qnx_key_id;
    const char              *qnx_hmac_secret;
    const char              *buoy_peer_id;      /* e.g. "buoy.office.1" */
    const char              *buoy_entity_id;    /* e.g. "buoy.office" */
    const char              *buoy_key_id;
    const char              *buoy_hmac_secret;
    claw_buoy_qnx_alert_cb_t on_alert;
    void                    *user_ctx;
} claw_buoy_qnx_config_t;

/* Starts the local-LAN QNX UDP listener task independently of OpenClaw Gateway state. */
esp_err_t claw_buoy_qnx_lan_start(const claw_buoy_qnx_config_t *cfg);

/* Sends a signed protocol/v1 ack_event for the currently active unacked QNX alert over LAN. */
esp_err_t claw_buoy_qnx_send_ack(void);

/* Copies the latest authoritative QNX alert state for UI rendering. */
bool claw_buoy_qnx_get_state(claw_buoy_qnx_state_t *out);

/* Publishes an optional signed AHT20 sensor_observation frame directly to QNX over LAN. */
esp_err_t claw_buoy_qnx_send_aht20(double temp_c, double humidity_pct, bool ok);

#ifdef __cplusplus
}
#endif
