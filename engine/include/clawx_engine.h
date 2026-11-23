#ifndef CLAWX_ENGINE_H
#define CLAWX_ENGINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CLAWX_BOOT_ID_MAX 32
#define CLAWX_MAX_ACTIONS 16

typedef enum {
    CLAWX_QUALITY_OK = 0,
    CLAWX_QUALITY_DEGRADED = 1,
    CLAWX_QUALITY_UNAVAILABLE = 2
} clawx_quality_t;

typedef enum {
    CLAWX_STATE_NORMAL = 0,
    CLAWX_STATE_UNAVAILABLE = 1,
    CLAWX_STATE_WARNING_1 = 2,
    CLAWX_STATE_WARNING_1_ESCALATED = 3,
    CLAWX_STATE_WARNING_2 = 4
} clawx_state_t;

typedef enum {
    CLAWX_CLASS_NONE = 0,
    CLAWX_CLASS_ROOM_INCIDENT = 1,
    CLAWX_CLASS_WEATHER = 2,
    CLAWX_CLASS_UNKNOWN = 3
} clawx_classification_t;

typedef enum {
    CLAWX_OUTDOOR_MISSING = 0,
    CLAWX_OUTDOOR_FRESH = 1,
    CLAWX_OUTDOOR_STALE = 2
} clawx_outdoor_status_t;

typedef enum {
    CLAWX_TIMER_NONE = 0,
    CLAWX_TIMER_WARN1_SUSTAIN = 1,
    CLAWX_TIMER_ACK_DEADLINE = 2,
    CLAWX_TIMER_WARN2_SUSTAIN = 3,
    CLAWX_TIMER_WARN2_PERSIST = 4,
    CLAWX_TIMER_RECOVERY_SUSTAIN = 5,
    CLAWX_TIMER_INDOOR_STALE = 6,
    CLAWX_TIMER_OUTDOOR_STALE = 7
} clawx_timer_kind_t;

typedef enum {
    CLAWX_ACT_NONE = 0,
    CLAWX_ACT_BUOY_ALERT = 1,
    CLAWX_ACT_BUOY_ACK_SYNC = 2,
    CLAWX_ACT_BUOY_CLEAR = 3,
    CLAWX_ACT_BUOY_UNAVAILABLE = 4,
    CLAWX_ACT_BUOY_PERSONALITY = 5,
    CLAWX_ACT_LOCAL_ACTUATOR = 6,
    CLAWX_ACT_ESCALATE_UPSTREAM = 7,
    CLAWX_ACT_TIMER_ARM = 8,
    CLAWX_ACT_TIMER_CANCEL = 9,
    CLAWX_ACT_EVENT_DROPPED = 10
} clawx_action_kind_t;

typedef enum {
    CLAWX_DROP_NONE = 0,
    CLAWX_DROP_DUPLICATE_OBS = 1,
    CLAWX_DROP_OUT_OF_ORDER_OBS = 2,
    CLAWX_DROP_INVALID_REBOOT_SEQ = 3,
    CLAWX_DROP_STALE_PULSE = 4,
    CLAWX_DROP_STALE_ACK = 5,
    CLAWX_DROP_STALE_PERSONALITY = 6
} clawx_drop_reason_t;

typedef struct {
    int32_t  warn1_temp_mc;
    uint64_t warn1_sustain_ms;
    uint64_t ack_window_ms;
    int32_t  warn2_temp_mc;
    uint64_t warn2_sustain_ms;
    uint64_t warn2_persist_ms;
    int32_t  recovery_temp_mc;
    uint64_t recovery_sustain_ms;
    int32_t  outdoor_cool_margin_mc;
    uint64_t personality_deadline_ms;
} clawx_config_t;

typedef struct {
    char            boot_id[CLAWX_BOOT_ID_MAX];
    uint32_t        seq;
    uint64_t        observed_ms;
    uint64_t        freshness_ttl_ms;
    int32_t         temp_mc;
    clawx_quality_t quality;
} clawx_obs_t;

typedef struct {
    clawx_action_kind_t    kind;
    clawx_state_t          state;
    clawx_classification_t classification;
    clawx_timer_kind_t     timer_kind;
    clawx_drop_reason_t    drop_reason;
    uint32_t               event_id;
    uint32_t               revision;
    uint64_t               deadline_ms;
    bool                   room_fault;
    bool                   urgent;
    char                   personality_text[168];
} clawx_action_t;

typedef struct {
    clawx_action_t items[CLAWX_MAX_ACTIONS];
    size_t         count;
    bool           overflow;
} clawx_output_t;

typedef struct {
    bool            seen;
    char            boot_id[CLAWX_BOOT_ID_MAX];
    uint32_t        last_seq;
    uint64_t        observed_ms;
    uint64_t        freshness_ttl_ms;
    int32_t         temp_mc;
    clawx_quality_t quality;
    bool            fresh;
} clawx_sensor_state_t;

typedef struct {
    clawx_config_t         cfg;
    clawx_state_t          state;
    clawx_classification_t classification;
    uint32_t               event_id;
    uint32_t               revision;
    bool                   acked;
    bool                   escalated;
    uint64_t               ack_deadline_ms;
    uint64_t               personality_deadline_ms;
    uint64_t               warn1_raised_ms;

    bool                   warn1_pending;
    uint64_t               warn1_since_ms;
    bool                   warn2_pending;
    uint64_t               warn2_since_ms;
    bool                   warn2_persist_overdue;
    bool                   recovery_pending;
    uint64_t               recovery_since_ms;

    /* One normalized indoor sensor stream per room engine instance; multi-sensor
     * deduplication/aggregation across rooms lives in the ingress wrapper. */
    clawx_sensor_state_t   indoor;
    clawx_sensor_state_t   outdoor;
} clawx_engine_t;

clawx_config_t clawx_default_config(void);
void clawx_engine_init(clawx_engine_t *eng, const clawx_config_t *cfg);

clawx_outdoor_status_t clawx_outdoor_status(const clawx_engine_t *eng, uint64_t now_ms);
clawx_classification_t clawx_classify_heat(const clawx_engine_t *eng, uint64_t now_ms);

void clawx_on_indoor_obs(clawx_engine_t *eng, const clawx_obs_t *obs, uint64_t now_ms, clawx_output_t *out);
void clawx_on_outdoor_obs(clawx_engine_t *eng, const clawx_obs_t *obs, uint64_t now_ms, clawx_output_t *out);
void clawx_on_ack(clawx_engine_t *eng, uint32_t event_id, uint32_t revision, uint64_t now_ms, clawx_output_t *out);
void clawx_on_timer(clawx_engine_t *eng, clawx_timer_kind_t kind, uint32_t event_id, uint64_t now_ms, clawx_output_t *out);
void clawx_on_personality(
    clawx_engine_t *eng,
    uint32_t event_id,
    uint32_t revision,
    uint64_t expires_ms,
    uint64_t now_ms,
    clawx_output_t *out
);

#endif
