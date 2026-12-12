#include "clawx_engine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failures = 0;

#define CHECK(cond)                                                                         \
    do {                                                                                    \
        if (!(cond)) {                                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                 \
            g_failures++;                                                                   \
            return;                                                                         \
        }                                                                                   \
    } while (0)

static const clawx_action_t *find_action(const clawx_output_t *out, clawx_action_kind_t kind) {
    size_t i;
    for (i = 0; i < out->count; ++i) {
        if (out->items[i].kind == kind) {
            return &out->items[i];
        }
    }
    return NULL;
}

static const clawx_action_t *find_timer(
    const clawx_output_t *out,
    clawx_action_kind_t kind,
    clawx_timer_kind_t tk
) {
    size_t i;
    for (i = 0; i < out->count; ++i) {
        if (out->items[i].kind == kind && out->items[i].timer_kind == tk) {
            return &out->items[i];
        }
    }
    return NULL;
}

static clawx_obs_t make_obs(
    const char *boot_id,
    uint32_t seq,
    uint64_t observed_ms,
    uint64_t ttl_ms,
    int32_t temp_mc,
    clawx_quality_t quality
) {
    clawx_obs_t o;
    memset(&o, 0, sizeof(o));
    snprintf(o.boot_id, sizeof(o.boot_id), "%s", boot_id);
    o.seq = seq;
    o.observed_ms = observed_ms;
    o.freshness_ttl_ms = ttl_ms;
    o.temp_mc = temp_mc;
    o.quality = quality;
    return o;
}

/* Extracts a numeric field inside the "readings" block of a protocol v1 fixture. */
static bool read_fixture_double(const char *filename, const char *key, double *val) {
    const char *env_dir = getenv("CLAWX_FIXTURE_DIR");
    const char *dirs[3];
    char path[512];
    FILE *fp = NULL;
    char buf[4096];
    size_t i;
    size_t n;
    char needle[64];
    char *readings;
    char *pos;
    char *end = NULL;

    dirs[0] = env_dir;
    dirs[1] = "../protocol/v1/fixtures/valid";
    dirs[2] = "protocol/v1/fixtures/valid";
    for (i = 0; i < 3 && !fp; ++i) {
        if (!dirs[i]) {
            continue;
        }
        snprintf(path, sizeof(path), "%s/%s", dirs[i], filename);
        fp = fopen(path, "rb");
    }
    if (!fp) {
        return false;
    }
    n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    buf[n] = '\0';

    readings = strstr(buf, "\"readings\"");
    if (!readings) {
        return false;
    }
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    pos = strstr(readings, needle);
    if (!pos) {
        return false;
    }
    pos = strchr(pos + strlen(needle), ':');
    if (!pos) {
        return false;
    }
    *val = strtod(pos + 1, &end);
    return end != pos + 1;
}

static void test_room_incident_ack_wins_deadline_boundary_race(void) {
    clawx_engine_t eng;
    clawx_output_t out;
    clawx_obs_t obs;
    const clawx_action_t *act;

    clawx_engine_init(&eng, NULL);

    /* Fresh cool outdoor reading (11.2 C) + hot indoor (27.4 C) => room_incident. */
    obs = make_obs("wx-1", 1, 1000, 600000, 11200, CLAWX_QUALITY_OK);
    clawx_on_outdoor_obs(&eng, &obs, 1000, &out);

    obs = make_obs("esp-1", 1, 10000, 30000, 27400, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 10000, &out);
    CHECK(eng.state == CLAWX_STATE_NORMAL);
    CHECK(find_timer(&out, CLAWX_ACT_TIMER_ARM, CLAWX_TIMER_WARN1_SUSTAIN) != NULL);

    clawx_on_timer(&eng, CLAWX_TIMER_WARN1_SUSTAIN, 0, 25000, &out);
    CHECK(eng.state == CLAWX_STATE_WARNING_1);
    CHECK(eng.event_id == 1);
    CHECK(eng.classification == CLAWX_CLASS_ROOM_INCIDENT);
    act = find_action(&out, CLAWX_ACT_BUOY_ALERT);
    CHECK(act != NULL && act->room_fault && act->deadline_ms == 40000);
    CHECK(find_timer(&out, CLAWX_ACT_TIMER_ARM, CLAWX_TIMER_ACK_DEADLINE)->deadline_ms == 40000);

    /* Ack arrives right on deadline boundary (40000 ms) before timer pulse. */
    clawx_on_ack(&eng, 1, 1, 40000, &out);
    CHECK(eng.acked);
    CHECK(find_timer(&out, CLAWX_ACT_TIMER_CANCEL, CLAWX_TIMER_ACK_DEADLINE) != NULL);
    CHECK(find_action(&out, CLAWX_ACT_BUOY_ACK_SYNC) != NULL);

    /* Late/racing deadline pulse carrying event_id=1 must be dropped without escalating. */
    clawx_on_timer(&eng, CLAWX_TIMER_ACK_DEADLINE, 1, 40000, &out);
    CHECK(eng.state == CLAWX_STATE_WARNING_1);
    CHECK(!eng.escalated);
    CHECK(find_action(&out, CLAWX_ACT_ESCALATE_UPSTREAM) == NULL);
    act = find_action(&out, CLAWX_ACT_EVENT_DROPPED);
    CHECK(act != NULL && act->drop_reason == CLAWX_DROP_STALE_PULSE);
}

static void test_deadline_boundary_timer_before_ack_escalates_room_fault(void) {
    clawx_engine_t eng;
    clawx_output_t out;
    clawx_obs_t obs;
    const clawx_action_t *esc;

    clawx_engine_init(&eng, NULL);

    obs = make_obs("wx-1", 1, 1000, 600000, 12000, CLAWX_QUALITY_OK);
    clawx_on_outdoor_obs(&eng, &obs, 1000, &out);
    obs = make_obs("esp-1", 1, 10000, 30000, 27500, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 10000, &out);
    clawx_on_timer(&eng, CLAWX_TIMER_WARN1_SUSTAIN, 0, 25000, &out);
    CHECK(eng.state == CLAWX_STATE_WARNING_1);

    /* A delayed timer pulse must not let a late packet win the race. */
    clawx_on_ack(&eng, 1, 1, 40001, &out);
    CHECK(!eng.acked && out.count == 1 && out.items[0].drop_reason == CLAWX_DROP_STALE_ACK);

    /* Timer fires at exact deadline before ack arrives. */
    clawx_on_timer(&eng, CLAWX_TIMER_ACK_DEADLINE, 1, 40000, &out);
    CHECK(eng.state == CLAWX_STATE_WARNING_1_ESCALATED);
    CHECK(eng.escalated);
    esc = find_action(&out, CLAWX_ACT_ESCALATE_UPSTREAM);
    CHECK(esc != NULL && esc->classification == CLAWX_CLASS_ROOM_INCIDENT && esc->room_fault);
    CHECK(find_action(&out, CLAWX_ACT_LOCAL_ACTUATOR) != NULL);

    /* Late ack still syncs Buoys without clearing the incident. */
    clawx_on_ack(&eng, 1, 2, 41000, &out);
    CHECK(eng.acked);
    CHECK(eng.state == CLAWX_STATE_WARNING_1_ESCALATED);
    CHECK(find_action(&out, CLAWX_ACT_BUOY_ACK_SYNC) != NULL);
}

static void test_both_hot_labels_weather_and_blocks_room_fault_escalation(void) {
    clawx_engine_t eng;
    clawx_output_t out;
    clawx_obs_t obs;
    const clawx_action_t *esc;

    clawx_engine_init(&eng, NULL);

    /* Indoor 28.0 C, fresh outdoor 26.5 C (diff 1.5 C < 4.0 C margin) => weather. */
    obs = make_obs("wx-1", 1, 1000, 600000, 26500, CLAWX_QUALITY_OK);
    clawx_on_outdoor_obs(&eng, &obs, 1000, &out);
    obs = make_obs("esp-1", 1, 10000, 30000, 28000, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 10000, &out);
    clawx_on_timer(&eng, CLAWX_TIMER_WARN1_SUSTAIN, 0, 25000, &out);

    CHECK(eng.state == CLAWX_STATE_WARNING_1);
    CHECK(eng.classification == CLAWX_CLASS_WEATHER);
    CHECK(find_action(&out, CLAWX_ACT_BUOY_ALERT) != NULL);

    clawx_on_timer(&eng, CLAWX_TIMER_ACK_DEADLINE, 1, 40000, &out);
    esc = find_action(&out, CLAWX_ACT_ESCALATE_UPSTREAM);
    CHECK(esc != NULL);
    CHECK(esc->classification == CLAWX_CLASS_WEATHER);
    CHECK(!esc->room_fault);
}

static void test_missing_and_stale_outdoor_never_suppresses_or_clears_indoor(void) {
    clawx_engine_t eng;
    clawx_output_t out;
    clawx_obs_t obs;
    const clawx_action_t *esc;

    clawx_engine_init(&eng, NULL);

    /* Case A: missing outdoor station entirely. */
    CHECK(clawx_outdoor_status(&eng, 10000) == CLAWX_OUTDOOR_MISSING);
    obs = make_obs("esp-1", 1, 10000, 30000, 27600, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 10000, &out);
    clawx_on_timer(&eng, CLAWX_TIMER_WARN1_SUSTAIN, 0, 25000, &out);
    CHECK(eng.state == CLAWX_STATE_WARNING_1);
    CHECK(eng.classification == CLAWX_CLASS_UNKNOWN);

    /* Case B: outdoor arrives then goes stale during active alert -> does NOT clear alert. */
    obs = make_obs("wx-1", 1, 26000, 5000, 26000, CLAWX_QUALITY_OK);
    clawx_on_outdoor_obs(&eng, &obs, 26000, &out);
    CHECK(clawx_outdoor_status(&eng, 26000) == CLAWX_OUTDOOR_FRESH);

    clawx_on_timer(&eng, CLAWX_TIMER_OUTDOOR_STALE, 1, 31001, &out);
    CHECK(clawx_outdoor_status(&eng, 31001) == CLAWX_OUTDOOR_STALE);
    CHECK(eng.state == CLAWX_STATE_WARNING_1);

    /* Unacknowledged escalation runs with unknown outdoor context (room_fault=true). */
    clawx_on_timer(&eng, CLAWX_TIMER_ACK_DEADLINE, 1, 40000, &out);
    esc = find_action(&out, CLAWX_ACT_ESCALATE_UPSTREAM);
    CHECK(esc != NULL && esc->classification == CLAWX_CLASS_UNKNOWN && esc->room_fault);
}

static void test_second_warning_after_ack_high_temp_and_persistence(void) {
    clawx_engine_t eng;
    clawx_output_t out;
    clawx_obs_t obs;
    const clawx_action_t *act;

    /* Part 1: High-temperature Warning 2 after Warning 1 ack dispatches all without ack wait. */
    clawx_engine_init(&eng, NULL);
    obs = make_obs("wx-1", 1, 1000, 600000, 10000, CLAWX_QUALITY_OK);
    clawx_on_outdoor_obs(&eng, &obs, 1000, &out);
    obs = make_obs("esp-1", 1, 10000, 30000, 27500, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 10000, &out);
    clawx_on_timer(&eng, CLAWX_TIMER_WARN1_SUSTAIN, 0, 25000, &out);
    clawx_on_ack(&eng, 1, 1, 30000, &out);
    CHECK(eng.acked && eng.state == CLAWX_STATE_WARNING_1);

    obs = make_obs("esp-1", 2, 35000, 30000, 30500, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 35000, &out);
    CHECK(find_timer(&out, CLAWX_ACT_TIMER_ARM, CLAWX_TIMER_WARN2_SUSTAIN) != NULL);

    clawx_on_timer(&eng, CLAWX_TIMER_WARN2_SUSTAIN, 1, 45000, &out);
    CHECK(eng.state == CLAWX_STATE_WARNING_2);
    CHECK(eng.event_id == 1);
    CHECK(find_action(&out, CLAWX_ACT_BUOY_ALERT) != NULL);
    CHECK(find_action(&out, CLAWX_ACT_LOCAL_ACTUATOR) != NULL);
    act = find_action(&out, CLAWX_ACT_ESCALATE_UPSTREAM);
    CHECK(act != NULL && act->urgent && act->room_fault);
    CHECK(find_timer(&out, CLAWX_ACT_TIMER_ARM, CLAWX_TIMER_ACK_DEADLINE) == NULL);

    /* Part 2: Persistent elevated temp after ack triggers Warning 2 via persist timer. */
    clawx_engine_init(&eng, NULL);
    obs = make_obs("esp-1", 1, 10000, 30000, 27500, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 10000, &out);
    clawx_on_timer(&eng, CLAWX_TIMER_WARN1_SUSTAIN, 0, 25000, &out);
    clawx_on_ack(&eng, 1, 1, 30000, &out);
    obs = make_obs("esp-1", 2, 130000, 30000, 27800, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 130000, &out);
    clawx_on_timer(&eng, CLAWX_TIMER_WARN2_PERSIST, 1, 145000, &out);
    CHECK(eng.state == CLAWX_STATE_WARNING_2);
    CHECK(find_action(&out, CLAWX_ACT_ESCALATE_UPSTREAM) != NULL);
}

static void test_hysteresis_and_sensor_silence_never_cooling(void) {
    clawx_engine_t eng;
    clawx_output_t out;
    clawx_obs_t obs;

    clawx_engine_init(&eng, NULL);
    obs = make_obs("esp-1", 1, 10000, 30000, 27500, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 10000, &out);
    clawx_on_timer(&eng, CLAWX_TIMER_WARN1_SUSTAIN, 0, 25000, &out);
    CHECK(eng.state == CLAWX_STATE_WARNING_1);

    /* Deadband 26.2 C (> 25.5 C recovery, < 27.0 C warn1): alert stays active, no recovery timer. */
    obs = make_obs("esp-1", 2, 30000, 30000, 26200, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 30000, &out);
    CHECK(eng.state == CLAWX_STATE_WARNING_1);
    CHECK(!eng.recovery_pending);

    /* Cooling to 25.0 C starts recovery timer, then silence interrupts -> NEVER recovers! */
    obs = make_obs("esp-1", 3, 35000, 10000, 25000, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 35000, &out);
    CHECK(eng.recovery_pending);

    clawx_on_timer(&eng, CLAWX_TIMER_INDOOR_STALE, 1, 45001, &out);
    CHECK(!eng.recovery_pending);
    CHECK(eng.state == CLAWX_STATE_WARNING_1);
    CHECK(find_action(&out, CLAWX_ACT_BUOY_UNAVAILABLE) != NULL);
    CHECK(find_action(&out, CLAWX_ACT_BUOY_CLEAR) == NULL);

    /* Stale recovery pulse arriving after silence must be dropped. */
    clawx_on_timer(&eng, CLAWX_TIMER_RECOVERY_SUSTAIN, 1, 50000, &out);
    CHECK(eng.state == CLAWX_STATE_WARNING_1);
    CHECK(find_action(&out, CLAWX_ACT_BUOY_CLEAR) == NULL);

    /* Fresh cool readings resume and complete sustained cooling recovery. */
    obs = make_obs("esp-1", 4, 60000, 30000, 24800, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 60000, &out);
    CHECK(eng.recovery_pending);
    clawx_on_timer(&eng, CLAWX_TIMER_RECOVERY_SUSTAIN, 1, 75000, &out);
    CHECK(eng.state == CLAWX_STATE_NORMAL);
    CHECK(find_action(&out, CLAWX_ACT_BUOY_CLEAR) != NULL);

    /* Silence while NORMAL moves to UNAVAILABLE, not cooling/alert. */
    clawx_on_timer(&eng, CLAWX_TIMER_INDOOR_STALE, 1, 90001, &out);
    CHECK(eng.state == CLAWX_STATE_UNAVAILABLE);
    CHECK(find_action(&out, CLAWX_ACT_BUOY_UNAVAILABLE) != NULL);
}

static void test_duplicate_out_of_order_reboot_and_personality_gate(void) {
    clawx_engine_t eng;
    clawx_output_t out;
    clawx_obs_t obs;
    const clawx_action_t *act;

    clawx_engine_init(&eng, NULL);

    obs = make_obs("esp-1", 5, 10000, 30000, 27500, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 10000, &out);

    /* Duplicate dropped. */
    clawx_on_indoor_obs(&eng, &obs, 11000, &out);
    act = find_action(&out, CLAWX_ACT_EVENT_DROPPED);
    CHECK(act != NULL && act->drop_reason == CLAWX_DROP_DUPLICATE_OBS);

    /* Out-of-order dropped. */
    obs = make_obs("esp-1", 4, 12000, 30000, 20000, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 12000, &out);
    act = find_action(&out, CLAWX_ACT_EVENT_DROPPED);
    CHECK(act != NULL && act->drop_reason == CLAWX_DROP_OUT_OF_ORDER_OBS);

    /* Reboot with seq != 1 dropped; reboot with seq == 1 accepted. */
    obs = make_obs("esp-2", 3, 13000, 30000, 27600, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 13000, &out);
    act = find_action(&out, CLAWX_ACT_EVENT_DROPPED);
    CHECK(act != NULL && act->drop_reason == CLAWX_DROP_INVALID_REBOOT_SEQ);

    obs = make_obs("esp-2", 1, 14000, 30000, 27600, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 14000, &out);
    CHECK(find_action(&out, CLAWX_ACT_EVENT_DROPPED) == NULL);

    /* Raise Warning 1 at 25000 ms (personality deadline = 40000 ms). */
    clawx_on_timer(&eng, CLAWX_TIMER_WARN1_SUSTAIN, 0, 25000, &out);
    CHECK(eng.event_id == 1 && eng.revision == 1);

    /* Valid personality before deadline accepted. */
    clawx_on_personality(&eng, 1, 1, 40000, 29000, &out);
    CHECK(find_action(&out, CLAWX_ACT_BUOY_PERSONALITY) != NULL);

    /* Late personality past deadline rejected. */
    clawx_on_personality(&eng, 1, 1, 45000, 40001, &out);
    act = find_action(&out, CLAWX_ACT_EVENT_DROPPED);
    CHECK(act != NULL && act->drop_reason == CLAWX_DROP_STALE_PERSONALITY);

    /* Stale revision after ack rejected. */
    clawx_on_ack(&eng, 1, 1, 31000, &out);
    clawx_on_personality(&eng, 1, 1, 40000, 32000, &out);
    act = find_action(&out, CLAWX_ACT_EVENT_DROPPED);
    CHECK(act != NULL && act->drop_reason == CLAWX_DROP_STALE_PERSONALITY);

    /* Outdoor duplicate & out-of-order rules match room sensor contract. */
    obs = make_obs("wx-1", 5, 32000, 600000, 11200, CLAWX_QUALITY_OK);
    clawx_on_outdoor_obs(&eng, &obs, 32000, &out);
    clawx_on_outdoor_obs(&eng, &obs, 32500, &out);
    act = find_action(&out, CLAWX_ACT_EVENT_DROPPED);
    CHECK(act != NULL && act->drop_reason == CLAWX_DROP_DUPLICATE_OBS);

    obs = make_obs("wx-1", 4, 31000, 600000, 11000, CLAWX_QUALITY_OK);
    clawx_on_outdoor_obs(&eng, &obs, 33000, &out);
    act = find_action(&out, CLAWX_ACT_EVENT_DROPPED);
    CHECK(act != NULL && act->drop_reason == CLAWX_DROP_OUT_OF_ORDER_OBS);
}

static int32_t degc_to_mc(double c) {
    return (int32_t)(c * 1000.0 + (c >= 0.0 ? 0.5 : -0.5));
}

static void test_protocol_v1_fixture_replay(void) {
    double indoor_c = 0.0;
    double outdoor_c = 0.0;
    clawx_engine_t eng;
    clawx_output_t out;
    clawx_obs_t obs;

    CHECK(read_fixture_double("obs_esp8266_room.json", "temp_c", &indoor_c));
    CHECK(read_fixture_double("obs_outdoor_fresh.json", "temp_c", &outdoor_c));

    clawx_engine_init(&eng, NULL);
    obs = make_obs("wx-adapter-001", 1, 12000, 600000, degc_to_mc(outdoor_c), CLAWX_QUALITY_OK);
    clawx_on_outdoor_obs(&eng, &obs, 12050, &out);
    obs = make_obs("esp-boot-001", 1, 10000, 30000, degc_to_mc(indoor_c), CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 10050, &out);
    clawx_on_timer(&eng, CLAWX_TIMER_WARN1_SUSTAIN, 0, 25050, &out);

    CHECK(eng.state == CLAWX_STATE_WARNING_1);
    CHECK(eng.classification == CLAWX_CLASS_ROOM_INCIDENT);
}

static void test_warn1_bump_rearms_warn2_sustain_and_persist_overdue(void) {
    clawx_engine_t eng;
    clawx_output_t out;
    clawx_obs_t obs;
    const clawx_action_t *act;

    /* Temp >= warn1 at t=10000 (WARN1_SUSTAIN @ 25000), then >= warn2 at t=20000 (WARN2_SUSTAIN @ 30000). */
    clawx_engine_init(&eng, NULL);
    obs = make_obs("esp-1", 1, 10000, 30000, 27500, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 10000, &out);
    obs = make_obs("esp-1", 2, 20000, 30000, 30500, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 20000, &out);

    /* WARN1_SUSTAIN fires at t=25000, bumping event_id 0->1 and re-arming WARN2_SUSTAIN with event_id=1. */
    clawx_on_timer(&eng, CLAWX_TIMER_WARN1_SUSTAIN, 0, 25000, &out);
    CHECK(eng.state == CLAWX_STATE_WARNING_1 && eng.event_id == 1);
    CHECK(find_timer(&out, CLAWX_ACT_TIMER_CANCEL, CLAWX_TIMER_WARN2_SUSTAIN) != NULL);
    act = find_timer(&out, CLAWX_ACT_TIMER_ARM, CLAWX_TIMER_WARN2_SUSTAIN);
    CHECK(act != NULL && act->event_id == 1 && act->deadline_ms == 30000);

    /* Re-armed WARN2_SUSTAIN fires cleanly at t=30000 with event_id=1. */
    clawx_on_timer(&eng, CLAWX_TIMER_WARN2_SUSTAIN, 1, 30000, &out);
    CHECK(eng.state == CLAWX_STATE_WARNING_2);

    /* Instant warn2_sustain_ms=0 cancels pending WARN1_SUSTAIN cleanly. */
    clawx_config_t cfg = clawx_default_config();
    cfg.warn2_sustain_ms = 0;
    clawx_engine_init(&eng, &cfg);
    obs = make_obs("esp-1", 1, 10000, 30000, 27500, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 10000, &out);
    obs = make_obs("esp-1", 2, 12000, 30000, 30500, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 12000, &out);
    CHECK(eng.state == CLAWX_STATE_WARNING_2);
    CHECK(find_timer(&out, CLAWX_ACT_TIMER_CANCEL, CLAWX_TIMER_WARN1_SUSTAIN) != NULL);

    /* Brief dip below warn1 at persist fire marks overdue; returning >= warn1 triggers Warning 2. */
    clawx_engine_init(&eng, NULL);
    obs = make_obs("esp-1", 1, 10000, 30000, 27500, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 10000, &out);
    clawx_on_timer(&eng, CLAWX_TIMER_WARN1_SUSTAIN, 0, 25000, &out);
    obs = make_obs("esp-1", 2, 140000, 30000, 26500, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 140000, &out);
    clawx_on_timer(&eng, CLAWX_TIMER_WARN2_PERSIST, 1, 145000, &out);
    CHECK(eng.state == CLAWX_STATE_WARNING_1 && eng.warn2_persist_overdue);
    obs = make_obs("esp-1", 3, 146000, 30000, 27200, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 146000, &out);
    CHECK(eng.state == CLAWX_STATE_WARNING_2);
}

static void test_clock_skew_overflow_and_null_guards(void) {
    clawx_engine_t eng;
    clawx_output_t out;
    clawx_obs_t obs;
    const clawx_action_t *act;

    /* NULL pointer safety. */
    clawx_engine_init(NULL, NULL);
    clawx_on_indoor_obs(NULL, NULL, 0, &out);
    clawx_on_outdoor_obs(NULL, NULL, 0, &out);
    clawx_on_ack(NULL, 1, 1, 0, &out);
    clawx_on_timer(NULL, CLAWX_TIMER_ACK_DEADLINE, 1, 0, &out);
    clawx_on_personality(NULL, 1, 1, 0, 0, &out);
    CHECK(clawx_outdoor_status(NULL, 0) == CLAWX_OUTDOOR_MISSING);
    CHECK(clawx_classify_heat(NULL, 0) == CLAWX_CLASS_UNKNOWN);

    /* Backward clock skew (now_ms < since_ms) must NOT wrap to UINT64_MAX and trip Warning 1. */
    clawx_engine_init(&eng, NULL);
    obs = make_obs("esp-1", 1, 20000, 30000, 27500, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 20000, &out);
    obs = make_obs("esp-1", 2, 19000, 30000, 27600, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 19000, &out);
    CHECK(eng.state == CLAWX_STATE_NORMAL);
    clawx_on_timer(&eng, CLAWX_TIMER_WARN1_SUSTAIN, 0, 19500, &out);
    CHECK(eng.state == CLAWX_STATE_NORMAL);

    /* Saturating deadline addition near UINT64_MAX + extreme int32 temps without UB. */
    clawx_engine_init(&eng, NULL);
    obs = make_obs("wx-1", 1, UINT64_MAX - 5, 30000, INT32_MIN, CLAWX_QUALITY_OK);
    clawx_on_outdoor_obs(&eng, &obs, UINT64_MAX - 5, &out);
    act = find_timer(&out, CLAWX_ACT_TIMER_ARM, CLAWX_TIMER_OUTDOOR_STALE);
    CHECK(act != NULL && act->deadline_ms == UINT64_MAX);
    obs = make_obs("esp-1", 1, UINT64_MAX - 5, 30000, INT32_MAX, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, UINT64_MAX - 5, &out);
    CHECK(clawx_classify_heat(&eng, UINT64_MAX - 5) == CLAWX_CLASS_ROOM_INCIDENT);
}

static void test_unavailable_recovery_emits_buoy_clear_and_alert_refresh(void) {
    clawx_engine_t eng;
    clawx_output_t out;
    clawx_obs_t obs;

    /* NORMAL -> UNAVAILABLE -> NORMAL emits CLAWX_ACT_BUOY_CLEAR so Buoy exits NO SIGNAL. */
    clawx_engine_init(&eng, NULL);
    obs = make_obs("esp-1", 1, 10000, 5000, 22000, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 10000, &out);
    clawx_on_timer(&eng, CLAWX_TIMER_INDOOR_STALE, 0, 15001, &out);
    CHECK(eng.state == CLAWX_STATE_UNAVAILABLE);

    obs = make_obs("esp-1", 2, 20000, 5000, 22100, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 20000, &out);
    CHECK(eng.state == CLAWX_STATE_NORMAL);
    CHECK(find_action(&out, CLAWX_ACT_BUOY_CLEAR) != NULL);

    /* Active alert -> sensor silence -> sensor returns emits CLAWX_ACT_BUOY_ALERT refresh. */
    obs = make_obs("esp-1", 3, 25000, 30000, 28000, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 25000, &out);
    clawx_on_timer(&eng, CLAWX_TIMER_WARN1_SUSTAIN, 0, 40000, &out);
    CHECK(eng.state == CLAWX_STATE_WARNING_1);
    clawx_on_timer(&eng, CLAWX_TIMER_INDOOR_STALE, 1, 55001, &out);
    CHECK(eng.state == CLAWX_STATE_WARNING_1 && !eng.indoor.fresh);

    obs = make_obs("esp-1", 4, 60000, 30000, 27900, CLAWX_QUALITY_OK);
    clawx_on_indoor_obs(&eng, &obs, 60000, &out);
    CHECK(find_action(&out, CLAWX_ACT_BUOY_ALERT) != NULL);
}

int main(void) {
    test_room_incident_ack_wins_deadline_boundary_race();
    test_deadline_boundary_timer_before_ack_escalates_room_fault();
    test_both_hot_labels_weather_and_blocks_room_fault_escalation();
    test_missing_and_stale_outdoor_never_suppresses_or_clears_indoor();
    test_second_warning_after_ack_high_temp_and_persistence();
    test_hysteresis_and_sensor_silence_never_cooling();
    test_duplicate_out_of_order_reboot_and_personality_gate();
    test_protocol_v1_fixture_replay();
    test_warn1_bump_rearms_warn2_sustain_and_persist_overdue();
    test_clock_skew_overflow_and_null_guards();
    test_unavailable_recovery_emits_buoy_clear_and_alert_refresh();

    if (g_failures > 0) {
        fprintf(stderr, "FAILED: %d assertions failed\n", g_failures);
        return 1;
    }
    printf("OK: all 11 virtual-clock state machine test suites passed\n");
    return 0;
}
