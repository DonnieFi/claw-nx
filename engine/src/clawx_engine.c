#include "clawx_engine.h"

#include <string.h>

static uint64_t u64_add_sat(uint64_t a, uint64_t b) {
    return (UINT64_MAX - a < b) ? UINT64_MAX : (a + b);
}

static uint64_t u64_elapsed(uint64_t now_ms, uint64_t since_ms) {
    return (now_ms >= since_ms) ? (now_ms - since_ms) : 0;
}

static void output_reset(clawx_output_t *out) {
    if (out) {
        memset(out, 0, sizeof(*out));
    }
}

static void emit(clawx_output_t *out, clawx_action_t act) {
    if (!out) {
        return;
    }
    if (out->count < CLAWX_MAX_ACTIONS) {
        out->items[out->count++] = act;
    } else {
        out->overflow = true;
    }
}

static void emit_drop(clawx_output_t *out, clawx_drop_reason_t reason, uint32_t event_id, uint32_t revision) {
    clawx_action_t a;
    memset(&a, 0, sizeof(a));
    a.kind = CLAWX_ACT_EVENT_DROPPED;
    a.drop_reason = reason;
    a.event_id = event_id;
    a.revision = revision;
    emit(out, a);
}

static void emit_timer_arm(clawx_output_t *out, clawx_timer_kind_t tk, uint32_t event_id, uint64_t fire_at_ms) {
    clawx_action_t a;
    memset(&a, 0, sizeof(a));
    a.kind = CLAWX_ACT_TIMER_ARM;
    a.timer_kind = tk;
    a.event_id = event_id;
    a.deadline_ms = fire_at_ms;
    emit(out, a);
}

static void emit_timer_cancel(clawx_output_t *out, clawx_timer_kind_t tk, uint32_t event_id) {
    clawx_action_t a;
    memset(&a, 0, sizeof(a));
    a.kind = CLAWX_ACT_TIMER_CANCEL;
    a.timer_kind = tk;
    a.event_id = event_id;
    emit(out, a);
}

static bool is_alert_active(clawx_state_t st) {
    return st == CLAWX_STATE_WARNING_1 ||
           st == CLAWX_STATE_WARNING_1_ESCALATED ||
           st == CLAWX_STATE_WARNING_2;
}

static bool sensor_is_fresh(const clawx_sensor_state_t *s, uint64_t now_ms) {
    if (!s->seen || !s->fresh || s->quality == CLAWX_QUALITY_UNAVAILABLE) {
        return false;
    }
    /* Reject observations stamped further in the future than their own TTL. */
    if (now_ms < s->observed_ms) {
        return (s->observed_ms - now_ms) <= s->freshness_ttl_ms;
    }
    return (now_ms - s->observed_ms) <= s->freshness_ttl_ms;
}

static void copy_boot_id(char dst[CLAWX_BOOT_ID_MAX], const char src[CLAWX_BOOT_ID_MAX]) {
    size_t i;
    for (i = 0; i + 1 < CLAWX_BOOT_ID_MAX && src[i] != '\0'; ++i) {
        dst[i] = src[i];
    }
    dst[i] = '\0';
}

/* Tracks per-sensor boot epoch and sequence; rejects duplicates, out-of-order, and bad reboots. */
static bool accept_sensor_obs(
    clawx_sensor_state_t *s,
    const clawx_obs_t *obs,
    uint64_t now_ms,
    uint32_t active_event_id,
    uint32_t active_revision,
    clawx_output_t *out
) {
    uint64_t anchored_observed;

    if (obs->seq == 0 || obs->boot_id[0] == '\0' || obs->freshness_ttl_ms == 0) {
        emit_drop(out, CLAWX_DROP_INVALID_REBOOT_SEQ, active_event_id, active_revision);
        return false;
    }
    if (s->seen) {
        if (strncmp(s->boot_id, obs->boot_id, CLAWX_BOOT_ID_MAX) == 0) {
            if (obs->seq == s->last_seq) {
                emit_drop(out, CLAWX_DROP_DUPLICATE_OBS, active_event_id, active_revision);
                return false;
            }
            if (obs->seq < s->last_seq) {
                emit_drop(out, CLAWX_DROP_OUT_OF_ORDER_OBS, active_event_id, active_revision);
                return false;
            }
        } else if (obs->seq != 1) {
            emit_drop(out, CLAWX_DROP_INVALID_REBOOT_SEQ, active_event_id, active_revision);
            return false;
        }
    }

    /* Anchor future-stamped observations to local monotonic now_ms so they cannot stay fresh forever. */
    anchored_observed = (obs->observed_ms > now_ms) ? now_ms : obs->observed_ms;

    s->seen = true;
    copy_boot_id(s->boot_id, obs->boot_id);
    s->last_seq = obs->seq;
    s->observed_ms = anchored_observed;
    s->freshness_ttl_ms = obs->freshness_ttl_ms;
    s->temp_mc = obs->temp_mc;
    s->quality = obs->quality;
    s->fresh = (obs->quality != CLAWX_QUALITY_UNAVAILABLE) &&
               (u64_elapsed(now_ms, anchored_observed) <= obs->freshness_ttl_ms);
    return true;
}

static void cancel_sustain_timers(clawx_engine_t *eng, clawx_output_t *out) {
    if (eng->warn1_pending) {
        eng->warn1_pending = false;
        emit_timer_cancel(out, CLAWX_TIMER_WARN1_SUSTAIN, eng->event_id);
    }
    if (eng->warn2_pending) {
        eng->warn2_pending = false;
        emit_timer_cancel(out, CLAWX_TIMER_WARN2_SUSTAIN, eng->event_id);
    }
    if (eng->recovery_pending) {
        eng->recovery_pending = false;
        emit_timer_cancel(out, CLAWX_TIMER_RECOVERY_SUSTAIN, eng->event_id);
    }
}

static void raise_warning_1(clawx_engine_t *eng, uint64_t now_ms, clawx_output_t *out) {
    clawx_action_t a;
    uint32_t prev_event = eng->event_id;

    eng->warn1_pending = false;
    if (eng->recovery_pending) {
        eng->recovery_pending = false;
        emit_timer_cancel(out, CLAWX_TIMER_RECOVERY_SUSTAIN, prev_event);
    }

    eng->event_id += 1;
    eng->revision = 1;
    eng->state = CLAWX_STATE_WARNING_1;
    eng->classification = clawx_classify_heat(eng, now_ms);
    eng->acked = false;
    eng->escalated = false;
    eng->warn2_persist_overdue = false;
    eng->warn1_raised_ms = now_ms;
    eng->ack_deadline_ms = u64_add_sat(now_ms, eng->cfg.ack_window_ms);
    eng->personality_deadline_ms = u64_add_sat(now_ms, eng->cfg.personality_deadline_ms);

    /* Re-key any in-flight WARN2_SUSTAIN timer onto the new event_id so it is not dropped as stale. */
    if (eng->warn2_pending) {
        emit_timer_cancel(out, CLAWX_TIMER_WARN2_SUSTAIN, prev_event);
        emit_timer_arm(
            out,
            CLAWX_TIMER_WARN2_SUSTAIN,
            eng->event_id,
            u64_add_sat(eng->warn2_since_ms, eng->cfg.warn2_sustain_ms)
        );
    }

    memset(&a, 0, sizeof(a));
    a.kind = CLAWX_ACT_BUOY_ALERT;
    a.state = eng->state;
    a.classification = eng->classification;
    a.event_id = eng->event_id;
    a.revision = eng->revision;
    a.deadline_ms = eng->ack_deadline_ms;
    a.room_fault = (eng->classification != CLAWX_CLASS_WEATHER);
    emit(out, a);

    emit_timer_arm(out, CLAWX_TIMER_ACK_DEADLINE, eng->event_id, eng->ack_deadline_ms);
    if (eng->cfg.warn2_persist_ms > 0) {
        emit_timer_arm(out, CLAWX_TIMER_WARN2_PERSIST, eng->event_id, u64_add_sat(now_ms, eng->cfg.warn2_persist_ms));
    }
}

static void raise_warning_2(clawx_engine_t *eng, uint64_t now_ms, clawx_output_t *out) {
    clawx_action_t a;
    bool was_active = is_alert_active(eng->state);

    if (was_active) {
        emit_timer_cancel(out, CLAWX_TIMER_ACK_DEADLINE, eng->event_id);
        emit_timer_cancel(out, CLAWX_TIMER_WARN2_PERSIST, eng->event_id);
    }
    cancel_sustain_timers(eng, out);
    eng->warn2_persist_overdue = false;

    if (!was_active) {
        eng->event_id += 1;
        eng->revision = 1;
        eng->acked = false;
    } else {
        eng->revision += 1;
    }

    eng->state = CLAWX_STATE_WARNING_2;
    eng->classification = clawx_classify_heat(eng, now_ms);
    eng->escalated = true;
    eng->ack_deadline_ms = 0;
    eng->personality_deadline_ms = u64_add_sat(now_ms, eng->cfg.personality_deadline_ms);

    memset(&a, 0, sizeof(a));
    a.kind = CLAWX_ACT_BUOY_ALERT;
    a.state = eng->state;
    a.classification = eng->classification;
    a.event_id = eng->event_id;
    a.revision = eng->revision;
    a.room_fault = (eng->classification != CLAWX_CLASS_WEATHER);
    a.urgent = true;
    emit(out, a);

    a.kind = CLAWX_ACT_LOCAL_ACTUATOR;
    emit(out, a);

    a.kind = CLAWX_ACT_ESCALATE_UPSTREAM;
    emit(out, a);
}

static void complete_recovery(clawx_engine_t *eng, clawx_output_t *out) {
    clawx_action_t a;
    uint32_t old_event = eng->event_id;

    emit_timer_cancel(out, CLAWX_TIMER_ACK_DEADLINE, old_event);
    emit_timer_cancel(out, CLAWX_TIMER_WARN2_PERSIST, old_event);
    cancel_sustain_timers(eng, out);
    eng->warn2_persist_overdue = false;

    eng->revision += 1;
    eng->state = CLAWX_STATE_NORMAL;
    eng->classification = CLAWX_CLASS_NONE;
    eng->acked = false;
    eng->escalated = false;
    eng->ack_deadline_ms = 0;
    eng->personality_deadline_ms = 0;

    memset(&a, 0, sizeof(a));
    a.kind = CLAWX_ACT_BUOY_CLEAR;
    a.state = eng->state;
    a.event_id = old_event;
    a.revision = eng->revision;
    emit(out, a);

    a.kind = CLAWX_ACT_LOCAL_ACTUATOR;
    emit(out, a);
}

static void handle_indoor_unavailable(clawx_engine_t *eng, clawx_output_t *out) {
    clawx_action_t a;

    eng->indoor.fresh = false;
    /* Silence is unavailable, never cooling: cancel recovery and sustain timers. */
    cancel_sustain_timers(eng, out);

    if (eng->state == CLAWX_STATE_NORMAL) {
        eng->state = CLAWX_STATE_UNAVAILABLE;
    }

    memset(&a, 0, sizeof(a));
    a.kind = CLAWX_ACT_BUOY_UNAVAILABLE;
    a.state = eng->state;
    a.classification = eng->classification;
    a.event_id = eng->event_id;
    a.revision = eng->revision;
    emit(out, a);
}

static void evaluate_indoor_temp(clawx_engine_t *eng, uint64_t now_ms, bool was_unavail, clawx_output_t *out) {
    int32_t t = eng->indoor.temp_mc;

    if (eng->state == CLAWX_STATE_UNAVAILABLE) {
        clawx_action_t clr;
        eng->state = CLAWX_STATE_NORMAL;
        memset(&clr, 0, sizeof(clr));
        clr.kind = CLAWX_ACT_BUOY_CLEAR;
        clr.state = eng->state;
        clr.event_id = eng->event_id;
        clr.revision = eng->revision;
        emit(out, clr);
    } else if (was_unavail && is_alert_active(eng->state)) {
        clawx_action_t ref;
        memset(&ref, 0, sizeof(ref));
        ref.kind = CLAWX_ACT_BUOY_ALERT;
        ref.state = eng->state;
        ref.classification = eng->classification;
        ref.event_id = eng->event_id;
        ref.revision = eng->revision;
        ref.deadline_ms = eng->ack_deadline_ms;
        ref.room_fault = (eng->classification != CLAWX_CLASS_WEATHER);
        ref.urgent = (eng->state == CLAWX_STATE_WARNING_2);
        emit(out, ref);
    }

    /* If persistence window elapsed during a brief dip, returning >= warn1 triggers Warning 2. */
    if (eng->warn2_persist_overdue &&
        (eng->state == CLAWX_STATE_WARNING_1 || eng->state == CLAWX_STATE_WARNING_1_ESCALATED) &&
        t >= eng->cfg.warn1_temp_mc) {
        raise_warning_2(eng, now_ms, out);
        return;
    }

    /* High-temperature Warning 2 path runs even after Warning 1 acknowledgment. */
    if (eng->state != CLAWX_STATE_WARNING_2) {
        if (t >= eng->cfg.warn2_temp_mc) {
            if (!eng->warn2_pending) {
                eng->warn2_pending = true;
                eng->warn2_since_ms = now_ms;
                if (eng->cfg.warn2_sustain_ms == 0) {
                    raise_warning_2(eng, now_ms, out);
                    return;
                }
                emit_timer_arm(
                    out,
                    CLAWX_TIMER_WARN2_SUSTAIN,
                    eng->event_id,
                    u64_add_sat(now_ms, eng->cfg.warn2_sustain_ms)
                );
            } else if (u64_elapsed(now_ms, eng->warn2_since_ms) >= eng->cfg.warn2_sustain_ms) {
                raise_warning_2(eng, now_ms, out);
                return;
            }
        } else if (eng->warn2_pending) {
            eng->warn2_pending = false;
            emit_timer_cancel(out, CLAWX_TIMER_WARN2_SUSTAIN, eng->event_id);
        }
    }

    if (eng->state == CLAWX_STATE_NORMAL) {
        if (t >= eng->cfg.warn1_temp_mc) {
            if (!eng->warn1_pending) {
                eng->warn1_pending = true;
                eng->warn1_since_ms = now_ms;
                if (eng->cfg.warn1_sustain_ms == 0) {
                    raise_warning_1(eng, now_ms, out);
                    return;
                }
                emit_timer_arm(
                    out,
                    CLAWX_TIMER_WARN1_SUSTAIN,
                    eng->event_id,
                    u64_add_sat(now_ms, eng->cfg.warn1_sustain_ms)
                );
            } else if (u64_elapsed(now_ms, eng->warn1_since_ms) >= eng->cfg.warn1_sustain_ms) {
                raise_warning_1(eng, now_ms, out);
                return;
            }
        } else if (eng->warn1_pending) {
            eng->warn1_pending = false;
            emit_timer_cancel(out, CLAWX_TIMER_WARN1_SUSTAIN, eng->event_id);
        }
        return;
    }

    /* Active alert hysteresis: only temps <= recovery_temp_mc begin sustained cooling recovery. */
    if (t <= eng->cfg.recovery_temp_mc) {
        if (!eng->recovery_pending) {
            eng->recovery_pending = true;
            eng->recovery_since_ms = now_ms;
            if (eng->cfg.recovery_sustain_ms == 0) {
                complete_recovery(eng, out);
                return;
            }
            emit_timer_arm(
                out,
                CLAWX_TIMER_RECOVERY_SUSTAIN,
                eng->event_id,
                u64_add_sat(now_ms, eng->cfg.recovery_sustain_ms)
            );
        } else if (u64_elapsed(now_ms, eng->recovery_since_ms) >= eng->cfg.recovery_sustain_ms) {
            complete_recovery(eng, out);
        }
    } else if (eng->recovery_pending) {
        eng->recovery_pending = false;
        emit_timer_cancel(out, CLAWX_TIMER_RECOVERY_SUSTAIN, eng->event_id);
    }
}

clawx_config_t clawx_default_config(void) {
    clawx_config_t c;
    c.warn1_temp_mc = 27000;
    c.warn1_sustain_ms = 15000;
    c.ack_window_ms = 15000;
    c.warn2_temp_mc = 30000;
    c.warn2_sustain_ms = 10000;
    c.warn2_persist_ms = 120000;
    c.recovery_temp_mc = 25500;
    c.recovery_sustain_ms = 15000;
    c.outdoor_cool_margin_mc = 4000;
    c.personality_deadline_ms = 15000;
    return c;
}

void clawx_engine_init(clawx_engine_t *eng, const clawx_config_t *cfg) {
    if (!eng) {
        return;
    }
    memset(eng, 0, sizeof(*eng));
    eng->cfg = cfg ? *cfg : clawx_default_config();
    eng->state = CLAWX_STATE_NORMAL;
    eng->classification = CLAWX_CLASS_NONE;
}

clawx_outdoor_status_t clawx_outdoor_status(const clawx_engine_t *eng, uint64_t now_ms) {
    if (!eng || !eng->outdoor.seen) {
        return CLAWX_OUTDOOR_MISSING;
    }
    return sensor_is_fresh(&eng->outdoor, now_ms) ? CLAWX_OUTDOOR_FRESH : CLAWX_OUTDOOR_STALE;
}

clawx_classification_t clawx_classify_heat(const clawx_engine_t *eng, uint64_t now_ms) {
    int64_t diff_mc;
    if (!eng || clawx_outdoor_status(eng, now_ms) != CLAWX_OUTDOOR_FRESH) {
        return CLAWX_CLASS_UNKNOWN;
    }
    diff_mc = (int64_t)eng->indoor.temp_mc - (int64_t)eng->outdoor.temp_mc;
    if (diff_mc >= (int64_t)eng->cfg.outdoor_cool_margin_mc) {
        return CLAWX_CLASS_ROOM_INCIDENT;
    }
    return CLAWX_CLASS_WEATHER;
}

void clawx_on_indoor_obs(clawx_engine_t *eng, const clawx_obs_t *obs, uint64_t now_ms, clawx_output_t *out) {
    bool was_unavail;
    output_reset(out);
    if (!eng || !obs) {
        return;
    }
    was_unavail = (eng->state == CLAWX_STATE_UNAVAILABLE) || (eng->indoor.seen && !eng->indoor.fresh);
    if (!accept_sensor_obs(&eng->indoor, obs, now_ms, eng->event_id, eng->revision, out)) {
        return;
    }
    if (!eng->indoor.fresh) {
        handle_indoor_unavailable(eng, out);
        return;
    }
    emit_timer_arm(
        out,
        CLAWX_TIMER_INDOOR_STALE,
        eng->event_id,
        u64_add_sat(u64_add_sat(eng->indoor.observed_ms, eng->indoor.freshness_ttl_ms), 1)
    );
    evaluate_indoor_temp(eng, now_ms, was_unavail, out);
}

void clawx_on_outdoor_obs(clawx_engine_t *eng, const clawx_obs_t *obs, uint64_t now_ms, clawx_output_t *out) {
    output_reset(out);
    if (!eng || !obs) {
        return;
    }
    if (!accept_sensor_obs(&eng->outdoor, obs, now_ms, eng->event_id, eng->revision, out)) {
        return;
    }
    if (eng->outdoor.fresh) {
        emit_timer_arm(
            out,
            CLAWX_TIMER_OUTDOOR_STALE,
            eng->event_id,
            u64_add_sat(u64_add_sat(eng->outdoor.observed_ms, eng->outdoor.freshness_ttl_ms), 1)
        );
    }
}

void clawx_on_ack(clawx_engine_t *eng, uint32_t event_id, uint32_t revision, uint64_t now_ms, clawx_output_t *out) {
    clawx_action_t a;
    output_reset(out);
    if (!eng) {
        return;
    }

    if (!is_alert_active(eng->state) || event_id != eng->event_id || revision == 0 || revision > eng->revision) {
        emit_drop(out, CLAWX_DROP_STALE_ACK, event_id, revision);
        return;
    }
    /* A queued pulse can run late. Only an ACK received by the deadline may cancel it. */
    if (eng->acked || (eng->state == CLAWX_STATE_WARNING_1 && now_ms > eng->ack_deadline_ms)) {
        emit_drop(out, CLAWX_DROP_STALE_ACK, event_id, revision);
        return;
    }

    eng->acked = true;
    eng->revision += 1;

    if (eng->state == CLAWX_STATE_WARNING_1) {
        emit_timer_cancel(out, CLAWX_TIMER_ACK_DEADLINE, eng->event_id);
    }

    memset(&a, 0, sizeof(a));
    a.kind = CLAWX_ACT_BUOY_ACK_SYNC;
    a.state = eng->state;
    a.classification = eng->classification;
    a.event_id = eng->event_id;
    a.revision = eng->revision;
    emit(out, a);
}

void clawx_on_timer(clawx_engine_t *eng, clawx_timer_kind_t kind, uint32_t event_id, uint64_t now_ms, clawx_output_t *out) {
    clawx_action_t a;
    output_reset(out);
    if (!eng) {
        return;
    }

    switch (kind) {
    case CLAWX_TIMER_ACK_DEADLINE:
        if (event_id != eng->event_id || eng->state != CLAWX_STATE_WARNING_1 || eng->acked) {
            emit_drop(out, CLAWX_DROP_STALE_PULSE, event_id, eng->revision);
            return;
        }
        eng->state = CLAWX_STATE_WARNING_1_ESCALATED;
        eng->escalated = true;
        eng->revision += 1;
        eng->classification = clawx_classify_heat(eng, now_ms);

        memset(&a, 0, sizeof(a));
        a.kind = CLAWX_ACT_LOCAL_ACTUATOR;
        a.state = eng->state;
        a.classification = eng->classification;
        a.event_id = eng->event_id;
        a.revision = eng->revision;
        a.room_fault = (eng->classification != CLAWX_CLASS_WEATHER);
        emit(out, a);

        a.kind = CLAWX_ACT_ESCALATE_UPSTREAM;
        emit(out, a);
        return;

    case CLAWX_TIMER_WARN1_SUSTAIN:
        if (event_id != eng->event_id || !eng->warn1_pending || eng->state != CLAWX_STATE_NORMAL ||
            !sensor_is_fresh(&eng->indoor, now_ms) ||
            u64_elapsed(now_ms, eng->warn1_since_ms) < eng->cfg.warn1_sustain_ms) {
            emit_drop(out, CLAWX_DROP_STALE_PULSE, event_id, eng->revision);
            return;
        }
        raise_warning_1(eng, now_ms, out);
        return;

    case CLAWX_TIMER_WARN2_SUSTAIN:
        if (event_id != eng->event_id || !eng->warn2_pending || eng->state == CLAWX_STATE_WARNING_2 ||
            !sensor_is_fresh(&eng->indoor, now_ms) ||
            u64_elapsed(now_ms, eng->warn2_since_ms) < eng->cfg.warn2_sustain_ms) {
            emit_drop(out, CLAWX_DROP_STALE_PULSE, event_id, eng->revision);
            return;
        }
        raise_warning_2(eng, now_ms, out);
        return;

    case CLAWX_TIMER_WARN2_PERSIST:
        if (event_id != eng->event_id ||
            (eng->state != CLAWX_STATE_WARNING_1 && eng->state != CLAWX_STATE_WARNING_1_ESCALATED) ||
            u64_elapsed(now_ms, eng->warn1_raised_ms) < eng->cfg.warn2_persist_ms) {
            emit_drop(out, CLAWX_DROP_STALE_PULSE, event_id, eng->revision);
            return;
        }
        if (!sensor_is_fresh(&eng->indoor, now_ms) || eng->indoor.temp_mc < eng->cfg.warn1_temp_mc) {
            eng->warn2_persist_overdue = true;
            return;
        }
        raise_warning_2(eng, now_ms, out);
        return;

    case CLAWX_TIMER_RECOVERY_SUSTAIN:
        if (event_id != eng->event_id || !eng->recovery_pending || !is_alert_active(eng->state) ||
            !sensor_is_fresh(&eng->indoor, now_ms) ||
            u64_elapsed(now_ms, eng->recovery_since_ms) < eng->cfg.recovery_sustain_ms) {
            emit_drop(out, CLAWX_DROP_STALE_PULSE, event_id, eng->revision);
            return;
        }
        complete_recovery(eng, out);
        return;

    case CLAWX_TIMER_INDOOR_STALE:
        if (!eng->indoor.seen || !eng->indoor.fresh || sensor_is_fresh(&eng->indoor, now_ms)) {
            emit_drop(out, CLAWX_DROP_STALE_PULSE, event_id, eng->revision);
            return;
        }
        handle_indoor_unavailable(eng, out);
        return;

    case CLAWX_TIMER_OUTDOOR_STALE:
        if (!eng->outdoor.seen || !eng->outdoor.fresh || sensor_is_fresh(&eng->outdoor, now_ms)) {
            emit_drop(out, CLAWX_DROP_STALE_PULSE, event_id, eng->revision);
            return;
        }
        eng->outdoor.fresh = false;
        return;

    case CLAWX_TIMER_NONE:
    default:
        emit_drop(out, CLAWX_DROP_STALE_PULSE, event_id, eng->revision);
        return;
    }
}

void clawx_on_personality(
    clawx_engine_t *eng,
    uint32_t event_id,
    uint32_t revision,
    uint64_t expires_ms,
    uint64_t now_ms,
    clawx_output_t *out
) {
    clawx_action_t a;
    output_reset(out);
    if (!eng) {
        return;
    }

    if (!is_alert_active(eng->state) ||
        event_id != eng->event_id ||
        revision != eng->revision ||
        now_ms > expires_ms ||
        now_ms > eng->personality_deadline_ms) {
        emit_drop(out, CLAWX_DROP_STALE_PERSONALITY, event_id, revision);
        return;
    }

    memset(&a, 0, sizeof(a));
    a.kind = CLAWX_ACT_BUOY_PERSONALITY;
    a.state = eng->state;
    a.classification = eng->classification;
    a.event_id = eng->event_id;
    a.revision = eng->revision;
    emit(out, a);
}
