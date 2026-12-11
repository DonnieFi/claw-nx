#if !defined(__QNX__)
#error "clawx_daemon.c targets QNX 8.0 (__QNX__)"
#endif

#include <errno.h>
#include <inttypes.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>
#include <sys/slog2.h>
#include <sys/socket.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#include "buoy_bridge.h"
#include "clawx_engine.h"
#include "light_adapter.h"
#include "outbox.h"
#include "sensor_ingress.h"

#define CLAWX_DEV_PATH         "/dev/clawx"
#define CLAWX_DEFAULT_STATEDIR "/tmp/clawx-state"
#define CLAWX_INBOX_CAP        32
#define CLAWX_OUTQ_CAP         32
#define CLAWX_TELEM_CAP        8
#define CLAWX_TIMER_SLOTS      8
#define CLAWX_SLOG_RULE        10U
#define CLAWX_SLOG_NET         20U
#define CLAWX_SLOG_IO          30U

/* Priority separation: rule/timer thread > LAN ingress and fanout > disk/HTTP I/O worker. */
#define CLAWX_PRIO_RULE        14
#define CLAWX_PRIO_NET         10
#define CLAWX_PRIO_IO          9

typedef enum {
    IN_KIND_OBS = 1,
    IN_KIND_BUOY_ACK = 2,
    IN_KIND_PERSONALITY = 3
} inbound_kind_t;

typedef struct {
    inbound_kind_t          kind;
    bool                    urgent;
    clawx_parsed_obs_t      obs;
    uint32_t                ack_event_id;
    uint32_t                ack_revision;
    clawx_personality_req_t personality;
    uint64_t                rx_mono_ms;
} inbound_item_t;

typedef struct {
    char     frame[CLAWX_MAX_MSG_BYTES + 1];
    size_t   len;
    uint32_t seq;
} telemetry_item_t;

typedef struct {
    clawx_action_t action;
    uint64_t       now_ms;
    char           utc_iso[32];
} outbound_job_t;

typedef struct {
    char     peer_id[64];
    char     entity_id[64];
    char     ip[64];
    uint16_t port;
} buoy_spec_storage_t;

typedef struct {
    dispatch_t            *dpp;
    int                    coid;
    int                    attach_id;
    bool                   attached_global;
    iofunc_attr_t          dev_attr;
    slog2_buffer_t         slog_buf;

    int                    inbox_pulse_code;
    int                    quit_pulse_code;
    int                    timer_pulse_codes[CLAWX_TIMER_SLOTS];
    timer_t                timers[CLAWX_TIMER_SLOTS];
    bool                   timer_created[CLAWX_TIMER_SLOTS];

    clawx_engine_t         eng;
    clawx_peer_auth_t      indoor_auth;
    clawx_peer_auth_t      outdoor_auth;
    clawx_qnx_signer_t     openclaw_signer;
    clawx_buoy_hub_t       buoy_hub;
    buoy_spec_storage_t    buoy_specs[CLAWX_MAX_BUOYS];
    size_t                 buoy_spec_count;
    clawx_light_config_t   light_cfg;
    clawx_light_state_t    light_st;
    bool                   light_enabled;
    clawx_outbox_t         outbox;
    clawx_outbox_signer_t  outbox_signer;
    const char            *adapter_ip;
    uint16_t               adapter_port;

    int                    sensor_fd;
    int                    buoy_fd;

    /* Bounded worker -> rule inbox (PTHREAD_PRIO_INHERIT, drop-oldest non-urgent on overload). */
    pthread_mutex_t        inbox_mu;
    inbound_item_t         inbox[CLAWX_INBOX_CAP];
    size_t                 inbox_count;
    uint32_t               dropped_inbound;

    /* Bounded rule -> I/O outbound queue (PTHREAD_PRIO_INHERIT + CLOCK_MONOTONIC condvar). */
    pthread_mutex_t        outq_mu;
    pthread_cond_t         outq_cv;
    outbound_job_t         outq[CLAWX_OUTQ_CAP];
    size_t                 outq_count;
    pthread_cond_t         local_cv;
    outbound_job_t         local_q[CLAWX_OUTQ_CAP];
    size_t                 local_count;
    telemetry_item_t       telem_q[CLAWX_TELEM_CAP];
    size_t                 telem_count;
    uint32_t               dropped_outbound;
    bool                   need_disk_sync;
    clawx_engine_t         eng_snapshot;
    uint32_t               snap_timer_fires;

    /* Metrics for timing/continuity evidence (pxl.13 / pxl.18 / pxl.22 / pxl.23 / pxl.29). */
    uint64_t               eval_count;
    uint64_t               eval_max_us;
    uint32_t               unblock_events;
    uint32_t               timer_fires;
    uint32_t               stale_pulse_drops;
    uint32_t               personality_accepted;
    uint32_t               personality_rejected;

    volatile sig_atomic_t  stop;
} daemon_ctx_t;

/* Static allocation avoids placing ~140 KB outbox state on main()'s QNX thread stack. */
static daemon_ctx_t g_daemon_ctx;
static daemon_ctx_t *g_ctx = NULL;

static bool is_stopped(const daemon_ctx_t *ctx) {
    return __atomic_load_n(&ctx->stop, __ATOMIC_ACQUIRE) != 0;
}

static void request_stop(daemon_ctx_t *ctx) {
    __atomic_store_n(&ctx->stop, 1, __ATOMIC_RELEASE);
}

static uint64_t mono_now_ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

static uint64_t mono_now_ms(void) {
    return mono_now_ns() / 1000000ULL;
}

static void utc_offset_iso(char *buf, size_t cap, int offset_sec) {
    time_t now = time(NULL) + (time_t)offset_sec;
    struct tm tm_utc;
    if (gmtime_r(&now, &tm_utc) != NULL && strftime(buf, cap, "%Y-%m-%dT%H:%M:%SZ", &tm_utc) > 0) {
        return;
    }
    snprintf(buf, cap, "1970-01-01T00:00:00Z");
}

static void utc_now_iso(char *buf, size_t cap) {
    utc_offset_iso(buf, cap, 0);
}

static bool parse_long_strict(const char *s, long min_val, long max_val, long *out) {
    char *end = NULL;
    long v;
    if (!s || s[0] == '\0') {
        return false;
    }
    errno = 0;
    v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v < min_val || v > max_val) {
        return false;
    }
    *out = v;
    return true;
}

/* Parses "<peer_id>@<ip>:<port>" or "<peer_id>,<entity_id>@<ip>:<port>" into persistent storage. */
static bool parse_buoy_spec(const char *spec, buoy_spec_storage_t *out) {
    const char *at;
    const char *colon;
    const char *comma;
    size_t left_len;
    size_t peer_len;
    size_t entity_len;
    size_t ip_len;
    long port_val = 0;

    if (!spec || !out) {
        return false;
    }
    at = strchr(spec, '@');
    if (!at || at == spec) {
        return false;
    }
    colon = strrchr(at + 1, ':');
    if (!colon || colon == at + 1) {
        return false;
    }
    left_len = (size_t)(at - spec);
    comma = memchr(spec, ',', left_len);
    if (comma != NULL) {
        peer_len = (size_t)(comma - spec);
        entity_len = (size_t)(at - (comma + 1));
    } else {
        peer_len = left_len;
        entity_len = left_len;
    }
    ip_len = (size_t)(colon - (at + 1));
    if (peer_len == 0 || entity_len == 0 ||
        peer_len >= sizeof(out->peer_id) ||
        entity_len >= sizeof(out->entity_id) ||
        ip_len >= sizeof(out->ip)) {
        return false;
    }
    if (!parse_long_strict(colon + 1, 1, 65535, &port_val)) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    memcpy(out->peer_id, spec, peer_len);
    out->peer_id[peer_len] = '\0';
    if (comma != NULL) {
        memcpy(out->entity_id, comma + 1, entity_len);
    } else {
        memcpy(out->entity_id, spec, entity_len);
    }
    out->entity_id[entity_len] = '\0';
    memcpy(out->ip, at + 1, ip_len);
    out->ip[ip_len] = '\0';
    out->port = (uint16_t)port_val;
    return true;
}

static const char *state_label(clawx_state_t st) {
    switch (st) {
    case CLAWX_STATE_NORMAL:              return "normal";
    case CLAWX_STATE_UNAVAILABLE:         return "unavailable";
    case CLAWX_STATE_WARNING_1:           return "warning_1";
    case CLAWX_STATE_WARNING_1_ESCALATED: return "warning_1_escalated";
    case CLAWX_STATE_WARNING_2:           return "warning_2";
    default:                              return "unknown";
    }
}

static const char *class_label(clawx_classification_t c) {
    switch (c) {
    case CLAWX_CLASS_ROOM_INCIDENT: return "room_incident";
    case CLAWX_CLASS_WEATHER:       return "weather";
    case CLAWX_CLASS_UNKNOWN:       return "unknown";
    case CLAWX_CLASS_NONE:
    default:                        return "none";
    }
}

static void log_slog(daemon_ctx_t *ctx, uint16_t code, uint8_t sev, uint32_t event_id, const char *msg) {
    if (ctx && ctx->slog_buf != NULL) {
        (void)slog2f(ctx->slog_buf, code, sev, "event_id=%" PRIu32 " %s", event_id, msg);
    }
}

static int init_pi_mutex(pthread_mutex_t *mu) {
    pthread_mutexattr_t attr;
    int rc;
    if (pthread_mutexattr_init(&attr) != 0) {
        return pthread_mutex_init(mu, NULL);
    }
    (void)pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
    rc = pthread_mutex_init(mu, &attr);
    (void)pthread_mutexattr_destroy(&attr);
    return rc;
}

static int init_mono_cond(pthread_cond_t *cv) {
    pthread_condattr_t attr;
    int rc;
    if (pthread_condattr_init(&attr) != 0) {
        return pthread_cond_init(cv, NULL);
    }
    (void)pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    rc = pthread_cond_init(cv, &attr);
    (void)pthread_condattr_destroy(&attr);
    return rc;
}

static void try_set_thread_prio(daemon_ctx_t *ctx, int prio, const char *role) {
    struct sched_param sp;
    int policy = SCHED_RR;
    if (pthread_getschedparam(pthread_self(), &policy, &sp) == 0) {
        sp.sched_priority = prio;
        if (pthread_setschedparam(pthread_self(), policy, &sp) != 0) {
            char msg[128];
            snprintf(msg, sizeof(msg), "role=%s prio=%d unchanged (%s)", role, prio, strerror(errno));
            log_slog(ctx, CLAWX_SLOG_RULE, SLOG2_WARNING, 0, msg);
        }
    }
}

static void on_term_signal(int sig) {
    (void)sig;
    if (g_ctx) {
        request_stop(g_ctx);
        if (g_ctx->coid >= 0) {
            (void)MsgSendPulse(g_ctx->coid, SIGEV_PULSE_PRIO_INHERIT, g_ctx->quit_pulse_code, 0);
        }
    }
}

static void disarm_engine_timer(daemon_ctx_t *ctx, clawx_timer_kind_t kind) {
    struct itimerspec zero;
    size_t idx = (size_t)kind;
    if (idx == 0 || idx >= CLAWX_TIMER_SLOTS || !ctx->timer_created[idx]) {
        return;
    }
    memset(&zero, 0, sizeof(zero));
    (void)timer_settime(ctx->timers[idx], 0, &zero, NULL);
}

static void arm_engine_timer(daemon_ctx_t *ctx, clawx_timer_kind_t kind, uint32_t event_id, uint64_t deadline_ms, uint64_t now_ms) {
    struct sigevent ev;
    struct itimerspec its;
    size_t idx = (size_t)kind;
    uint64_t delay_ms;

    if (idx == 0 || idx >= CLAWX_TIMER_SLOTS) {
        return;
    }
    if (ctx->timer_created[idx]) {
        (void)timer_delete(ctx->timers[idx]);
        ctx->timer_created[idx] = false;
    }

    SIGEV_PULSE_INT_INIT(
        &ev,
        ctx->coid,
        SIGEV_PULSE_PRIO_INHERIT,
        ctx->timer_pulse_codes[idx],
        (int)event_id
    );
    if (timer_create(CLOCK_MONOTONIC, &ev, &ctx->timers[idx]) != 0) {
        return;
    }
    ctx->timer_created[idx] = true;

    delay_ms = (deadline_ms > now_ms) ? (deadline_ms - now_ms) : 1ULL;
    memset(&its, 0, sizeof(its));
    its.it_value.tv_sec = (time_t)(delay_ms / 1000ULL);
    its.it_value.tv_nsec = (long)((delay_ms % 1000ULL) * 1000000ULL);
    (void)timer_settime(ctx->timers[idx], 0, &its, NULL);
}

static void publish_engine_snapshot(daemon_ctx_t *ctx, bool request_sync) {
    pthread_mutex_lock(&ctx->outq_mu);
    ctx->eng_snapshot = ctx->eng;
    ctx->snap_timer_fires = ctx->timer_fires;
    if (request_sync) {
        ctx->need_disk_sync = true;
        pthread_cond_signal(&ctx->outq_cv);
    }
    pthread_mutex_unlock(&ctx->outq_mu);
}

/* Caller holds outq_mu. Neither consumer holds it across any I/O. */
static void push_job(daemon_ctx_t *ctx, outbound_job_t *queue, size_t *count, const outbound_job_t *job) {
    if (*count == CLAWX_OUTQ_CAP) {
        size_t victim = 0;
        while (victim < *count && queue[victim].action.urgent) {
            ++victim;
        }
        ctx->dropped_outbound++;
        if (victim == *count) {
            if (!job->action.urgent) {
                return;
            }
            victim = 0;
        }
        --*count;
        if (victim < *count) {
            memmove(queue + victim, queue + victim + 1, (*count - victim) * sizeof(*queue));
        }
    }
    queue[(*count)++] = *job;
}

static void enqueue_outbound_job(daemon_ctx_t *ctx, const clawx_action_t *act, uint64_t now_ms, const char *utc) {
    outbound_job_t job = { .action = *act, .now_ms = now_ms };
    snprintf(job.utc_iso, sizeof(job.utc_iso), "%s", utc);
    pthread_mutex_lock(&ctx->outq_mu);
    if (ctx->buoy_fd >= 0 && ctx->buoy_hub.buoy_count && clawx_is_buoy_action(act->kind)) {
        push_job(ctx, ctx->local_q, &ctx->local_count, &job);
        pthread_cond_signal(&ctx->local_cv);
    }
    push_job(ctx, ctx->outq, &ctx->outq_count, &job);
    ctx->eng_snapshot = ctx->eng;
    ctx->snap_timer_fires = ctx->timer_fires;
    ctx->need_disk_sync = true;
    pthread_cond_signal(&ctx->outq_cv);
    pthread_mutex_unlock(&ctx->outq_mu);
}

/* Executes ONLY on the high-priority rule thread: zero blocking I/O allowed. */
static void handle_engine_output(daemon_ctx_t *ctx, const clawx_output_t *out, uint64_t now_ms) {
    char utc[32];
    size_t i;
    bool enqueued_any = false;

    utc_now_iso(utc, sizeof(utc));
    for (i = 0; i < out->count; ++i) {
        const clawx_action_t *a = &out->items[i];
        switch (a->kind) {
        case CLAWX_ACT_TIMER_ARM:
            arm_engine_timer(ctx, a->timer_kind, a->event_id, a->deadline_ms, now_ms);
            break;
        case CLAWX_ACT_TIMER_CANCEL:
            disarm_engine_timer(ctx, a->timer_kind);
            break;
        case CLAWX_ACT_EVENT_DROPPED:
            if (a->drop_reason == CLAWX_DROP_STALE_PULSE) {
                ctx->stale_pulse_drops++;
            }
            break;
        case CLAWX_ACT_BUOY_ALERT:
        case CLAWX_ACT_BUOY_ACK_SYNC:
        case CLAWX_ACT_BUOY_CLEAR:
        case CLAWX_ACT_BUOY_UNAVAILABLE:
        case CLAWX_ACT_BUOY_PERSONALITY:
        case CLAWX_ACT_LOCAL_ACTUATOR:
        case CLAWX_ACT_ESCALATE_UPSTREAM:
            enqueue_outbound_job(ctx, a, now_ms, utc);
            enqueued_any = true;
            break;
        case CLAWX_ACT_NONE:
        default:
            break;
        }
    }
    if (!enqueued_any) {
        publish_engine_snapshot(ctx, false);
    }
}

static void push_inbox_locked(daemon_ctx_t *ctx, const inbound_item_t *item) {
    if (ctx->inbox_count >= CLAWX_INBOX_CAP) {
        size_t victim = 0;
        size_t i;
        for (i = 0; i < ctx->inbox_count; ++i) {
            if (!ctx->inbox[i].urgent) {
                victim = i;
                break;
            }
        }
        if (victim + 1 < ctx->inbox_count) {
            memmove(&ctx->inbox[victim], &ctx->inbox[victim + 1], (ctx->inbox_count - victim - 1) * sizeof(ctx->inbox[0]));
        }
        ctx->inbox_count--;
        ctx->dropped_inbound++;
    }
    ctx->inbox[ctx->inbox_count++] = *item;
}

static bool push_inbox_item(daemon_ctx_t *ctx, const inbound_item_t *item) {
    pthread_mutex_lock(&ctx->inbox_mu);
    push_inbox_locked(ctx, item);
    pthread_mutex_unlock(&ctx->inbox_mu);

    return (MsgSendPulse(ctx->coid, SIGEV_PULSE_PRIO_INHERIT, ctx->inbox_pulse_code, 0) == 0);
}

static void enqueue_telemetry_frame(daemon_ctx_t *ctx, const char *frame, size_t len, uint32_t seq) {
    if (!ctx || !frame || len == 0 || len > CLAWX_MAX_MSG_BYTES || !ctx->adapter_ip || ctx->adapter_port == 0) {
        return;
    }
    pthread_mutex_lock(&ctx->outq_mu);
    if (ctx->telem_count >= CLAWX_TELEM_CAP) {
        memmove(&ctx->telem_q[0], &ctx->telem_q[1], (CLAWX_TELEM_CAP - 1) * sizeof(ctx->telem_q[0]));
        ctx->telem_count = CLAWX_TELEM_CAP - 1;
    }
    memcpy(ctx->telem_q[ctx->telem_count].frame, frame, len);
    ctx->telem_q[ctx->telem_count].frame[len] = '\0';
    ctx->telem_q[ctx->telem_count].len = len;
    ctx->telem_q[ctx->telem_count].seq = seq;
    ctx->telem_count++;
    pthread_cond_signal(&ctx->outq_cv);
    pthread_mutex_unlock(&ctx->outq_mu);
}

static int on_inbox_pulse(message_context_t *ctp, int code, unsigned flags, void *handle) {
    daemon_ctx_t *ctx = (daemon_ctx_t *)handle;
    inbound_item_t batch[CLAWX_INBOX_CAP];
    size_t n = 0;
    size_t i;

    (void)ctp;
    (void)code;
    (void)flags;

    pthread_mutex_lock(&ctx->inbox_mu);
    n = ctx->inbox_count;
    if (n > 0) {
        memcpy(batch, ctx->inbox, n * sizeof(batch[0]));
        ctx->inbox_count = 0;
    }
    pthread_mutex_unlock(&ctx->inbox_mu);

    for (i = 0; i < n; ++i) {
        clawx_output_t out;
        uint64_t t0_ns = mono_now_ns();
        uint64_t now_ms = t0_ns / 1000000ULL;
        uint64_t eval_us;

        if (batch[i].kind == IN_KIND_OBS) {
            clawx_ingress_apply_obs(&ctx->eng, &batch[i].obs, now_ms, &out);
        } else if (batch[i].kind == IN_KIND_BUOY_ACK) {
            clawx_on_ack(&ctx->eng, batch[i].ack_event_id, batch[i].ack_revision, now_ms, &out);
        } else if (batch[i].kind == IN_KIND_PERSONALITY) {
            char now_utc[32];
            char log_msg[256];
            uint64_t exp_qnx_ms = 0;
            size_t j;
            bool accepted = false;

            utc_now_iso(now_utc, sizeof(now_utc));
            /* Reject immediately if UTC expiry has already passed or relative window is non-positive. */
            if (batch[i].personality.expires_mono_ms > batch[i].personality.issued_mono_ms &&
                strcmp(now_utc, batch[i].personality.expires_utc) <= 0) {
                uint64_t rel_ms = batch[i].personality.expires_mono_ms - batch[i].personality.issued_mono_ms;
                exp_qnx_ms = now_ms + rel_ms;
            }
            clawx_on_personality(
                &ctx->eng,
                batch[i].personality.event_id,
                batch[i].personality.revision,
                exp_qnx_ms,
                now_ms,
                &out
            );
            for (j = 0; j < out.count; ++j) {
                if (out.items[j].kind == CLAWX_ACT_BUOY_PERSONALITY) {
                    snprintf(out.items[j].personality_text, sizeof(out.items[j].personality_text),
                             "%s", batch[i].personality.text);
                    accepted = true;
                }
            }
            if (accepted) {
                ctx->personality_accepted++;
                snprintf(log_msg, sizeof(log_msg), "personality_accepted rev=%" PRIu32 " text=%s",
                         batch[i].personality.revision, batch[i].personality.text);
                log_slog(ctx, CLAWX_SLOG_RULE, SLOG2_INFO, batch[i].personality.event_id, log_msg);
            } else {
                ctx->personality_rejected++;
                snprintf(log_msg, sizeof(log_msg),
                         "personality_rejected req_ev=%" PRIu32 " req_rev=%" PRIu32 " active_ev=%" PRIu32 " active_rev=%" PRIu32 " state=%s exp_utc=%s",
                         batch[i].personality.event_id, batch[i].personality.revision,
                         ctx->eng.event_id, ctx->eng.revision, state_label(ctx->eng.state),
                         batch[i].personality.expires_utc);
                log_slog(ctx, CLAWX_SLOG_RULE, SLOG2_WARNING, batch[i].personality.event_id, log_msg);
            }
        }
        handle_engine_output(ctx, &out, now_ms);

        eval_us = (mono_now_ns() - t0_ns) / 1000ULL;
        ctx->eval_count++;
        if (eval_us > ctx->eval_max_us) {
            ctx->eval_max_us = eval_us;
        }
    }
    return 0;
}

static int on_timer_pulse(message_context_t *ctp, int code, unsigned flags, void *handle) {
    daemon_ctx_t *ctx = (daemon_ctx_t *)handle;
    uint32_t ev_id = (uint32_t)ctp->msg->pulse.value.sival_int;
    clawx_timer_kind_t kind = CLAWX_TIMER_NONE;
    clawx_output_t out;
    uint64_t t0_ns = mono_now_ns();
    uint64_t now_ms = t0_ns / 1000000ULL;
    uint64_t eval_us;
    size_t idx;

    (void)flags;
    for (idx = 1; idx < CLAWX_TIMER_SLOTS; ++idx) {
        if (ctx->timer_pulse_codes[idx] == code) {
            kind = (clawx_timer_kind_t)idx;
            break;
        }
    }
    if (kind == CLAWX_TIMER_NONE) {
        return 0;
    }

    ctx->timer_fires++;
    clawx_on_timer(&ctx->eng, kind, ev_id, now_ms, &out);
    handle_engine_output(ctx, &out, now_ms);

    eval_us = (mono_now_ns() - t0_ns) / 1000ULL;
    ctx->eval_count++;
    if (eval_us > ctx->eval_max_us) {
        ctx->eval_max_us = eval_us;
    }
    return 0;
}

static int on_quit_pulse(message_context_t *ctp, int code, unsigned flags, void *handle) {
    daemon_ctx_t *ctx = (daemon_ctx_t *)handle;
    (void)ctp;
    (void)code;
    (void)flags;
    request_stop(ctx);
    return 0;
}

/* Resource manager /dev/clawx _IO_READ: returns bounded live JSON status without blocking. */
static int dev_io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb) {
    char status[512];
    int len;
    int nonblock = 0;
    int status_rc;
    uint32_t dropped_in;
    uint32_t dropped_out;

    if ((status_rc = iofunc_read_verify(ctp, msg, ocb, &nonblock)) != EOK) {
        return status_rc;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }
    if (!g_ctx) {
        return ENODEV;
    }

    pthread_mutex_lock(&g_ctx->inbox_mu);
    dropped_in = g_ctx->dropped_inbound;
    pthread_mutex_unlock(&g_ctx->inbox_mu);
    pthread_mutex_lock(&g_ctx->outq_mu);
    dropped_out = g_ctx->dropped_outbound;
    pthread_mutex_unlock(&g_ctx->outq_mu);

    len = snprintf(
        status,
        sizeof(status),
        "{\"state\":\"%s\",\"classification\":\"%s\",\"event_id\":%" PRIu32 ","
        "\"revision\":%" PRIu32 ",\"acked\":%s,\"eval_count\":%" PRIu64 ","
        "\"eval_max_us\":%" PRIu64 ",\"dropped_inbound\":%" PRIu32 ","
        "\"dropped_outbound\":%" PRIu32 ",\"stale_pulse_drops\":%" PRIu32 ","
        "\"personality_accepted\":%" PRIu32 ",\"personality_rejected\":%" PRIu32 "}\n",
        state_label(g_ctx->eng.state),
        class_label(g_ctx->eng.classification),
        g_ctx->eng.event_id,
        g_ctx->eng.revision,
        g_ctx->eng.acked ? "true" : "false",
        g_ctx->eval_count,
        g_ctx->eval_max_us,
        dropped_in,
        dropped_out,
        g_ctx->stale_pulse_drops,
        g_ctx->personality_accepted,
        g_ctx->personality_rejected
    );
    if (len < 0 || (size_t)len >= sizeof(status)) {
        return EIO;
    }
    if (ocb->offset >= len) {
        _IO_SET_READ_NBYTES(ctp, 0);
        return EOK;
    }
    {
        size_t avail = (size_t)(len - ocb->offset);
        size_t nbytes = ((size_t)msg->i.nbytes < avail) ? (size_t)msg->i.nbytes : avail;
        MsgReply(ctp->rcvid, (int)nbytes, status + ocb->offset, nbytes);
        ocb->offset += (off_t)nbytes;
        return _RESMGR_NOREPLY;
    }
}

static bool verify_buoy_sensor_obs(
    const daemon_ctx_t *ctx,
    const char *pkt,
    size_t len,
    clawx_parsed_obs_t *out
) {
    size_t k;
    for (k = 0; k < ctx->buoy_hub.buoy_count; ++k) {
        clawx_peer_auth_t bauth;
        bauth.peer_id = ctx->buoy_hub.buoys[k].peer_id;
        bauth.entity_id = ctx->buoy_hub.buoys[k].entity_id;
        bauth.key_id = ctx->buoy_hub.buoys[k].key_id;
        bauth.secret = ctx->buoy_hub.buoys[k].secret;
        if (clawx_parse_and_verify_obs(pkt, len, &bauth, out) == CLAWX_INGRESS_OK) {
            return true;
        }
    }
    return false;
}

/* Resource manager /dev/clawx _IO_WRITE: accepts bounded (<=2048 B) signed protocol/v1 JSON. */
static int dev_io_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb) {
    char buf[CLAWX_MAX_MSG_BYTES + 1];
    int status_rc;
    int nonblock = 0;
    size_t nbytes;
    clawx_parsed_obs_t parsed;
    clawx_output_t out;
    uint64_t t0_ns;
    uint64_t now_ms;
    uint64_t eval_us;

    if ((status_rc = iofunc_write_verify(ctp, msg, ocb, &nonblock)) != EOK) {
        return status_rc;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }
    nbytes = (size_t)msg->i.nbytes;
    if (nbytes == 0 || nbytes > CLAWX_MAX_MSG_BYTES) {
        return EMSGSIZE;
    }
    if (resmgr_msgread(ctp, buf, nbytes, sizeof(msg->i)) != (ssize_t)nbytes) {
        return EFAULT;
    }
    buf[nbytes] = '\0';

    if (!g_ctx) {
        return ENODEV;
    }
    if (clawx_parse_and_verify_obs(buf, nbytes, &g_ctx->indoor_auth, &parsed) != CLAWX_INGRESS_OK &&
        clawx_parse_and_verify_obs(buf, nbytes, &g_ctx->outdoor_auth, &parsed) != CLAWX_INGRESS_OK) {
        if (verify_buoy_sensor_obs(g_ctx, buf, nbytes, &parsed)) {
            enqueue_telemetry_frame(g_ctx, buf, nbytes, parsed.obs.seq);
            _IO_SET_WRITE_NBYTES(ctp, (int)nbytes);
            return EOK;
        }
        return EACCES;
    }

    t0_ns = mono_now_ns();
    now_ms = t0_ns / 1000000ULL;
    clawx_ingress_apply_obs(&g_ctx->eng, &parsed, now_ms, &out);
    handle_engine_output(g_ctx, &out, now_ms);
    enqueue_telemetry_frame(g_ctx, buf, nbytes, parsed.obs.seq);
    eval_us = (mono_now_ns() - t0_ns) / 1000ULL;
    g_ctx->eval_count++;
    if (eval_us > g_ctx->eval_max_us) {
        g_ctx->eval_max_us = eval_us;
    }
    _IO_SET_WRITE_NBYTES(ctp, (int)nbytes);
    return EOK;
}

/* Explicit _NTO_CHF_UNBLOCK handler so dead/interrupted clients never leak resmgr waiters. */
static int dev_io_unblock(resmgr_context_t *ctp, io_pulse_t *msg, RESMGR_OCB_T *ocb) {
    if (g_ctx) {
        g_ctx->unblock_events++;
    }
    return iofunc_unblock_default(ctp, msg, ocb);
}

/* Low-priority network ingress thread: owns blocking io-sock poll/recvfrom off the rule path. */
static void *net_ingress_thread(void *arg) {
    daemon_ctx_t *ctx = (daemon_ctx_t *)arg;
    char pkt[CLAWX_MAX_MSG_BYTES + 2];

    try_set_thread_prio(ctx, CLAWX_PRIO_NET, "net_ingress");

    while (!is_stopped(ctx)) {
        struct pollfd pfds[2];
        nfds_t nfds = 0;
        int rc;

        if (ctx->sensor_fd >= 0) {
            pfds[nfds].fd = ctx->sensor_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }
        if (ctx->buoy_fd >= 0) {
            pfds[nfds].fd = ctx->buoy_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }
        if (nfds == 0) {
            struct timespec ts = {0, 200000000L};
            (void)nanosleep(&ts, NULL);
            continue;
        }

        rc = poll(pfds, nfds, 250);
        if (rc <= 0) {
            continue;
        }

        for (nfds_t i = 0; i < nfds; ++i) {
            if (!(pfds[i].revents & POLLIN)) {
                continue;
            }
            ssize_t n = recvfrom(pfds[i].fd, pkt, sizeof(pkt), 0, NULL, NULL);
            if (n <= 0 || (size_t)n > CLAWX_MAX_MSG_BYTES) {
                continue;
            }

            if (pfds[i].fd == ctx->sensor_fd) {
                inbound_item_t item;
                memset(&item, 0, sizeof(item));
                if (clawx_parse_and_verify_obs(pkt, (size_t)n, &ctx->indoor_auth, &item.obs) == CLAWX_INGRESS_OK ||
                    clawx_parse_and_verify_obs(pkt, (size_t)n, &ctx->outdoor_auth, &item.obs) == CLAWX_INGRESS_OK) {
                    char lmsg[160];
                    snprintf(lmsg, sizeof(lmsg), "obs_rx scope=%s boot=%s seq=%" PRIu32 " temp_mc=%" PRId32 " q=%d",
                             item.obs.is_outdoor ? "outdoor" : "indoor",
                             item.obs.obs.boot_id, item.obs.obs.seq, item.obs.obs.temp_mc, (int)item.obs.obs.quality);
                    log_slog(ctx, CLAWX_SLOG_NET, SLOG2_INFO, ctx->eng.event_id, lmsg);
                    item.kind = IN_KIND_OBS;
                    item.urgent = !item.obs.is_outdoor;
                    item.rx_mono_ms = mono_now_ms();
                    (void)push_inbox_item(ctx, &item);
                    enqueue_telemetry_frame(ctx, pkt, (size_t)n, item.obs.obs.seq);
                } else if (verify_buoy_sensor_obs(ctx, pkt, (size_t)n, &item.obs)) {
                    char lmsg[160];
                    snprintf(lmsg, sizeof(lmsg), "obs_rx scope=buoy boot=%s seq=%" PRIu32 " temp_mc=%" PRId32 " q=%d",
                             item.obs.obs.boot_id, item.obs.obs.seq, item.obs.obs.temp_mc, (int)item.obs.obs.quality);
                    log_slog(ctx, CLAWX_SLOG_NET, SLOG2_INFO, ctx->eng.event_id, lmsg);
                    enqueue_telemetry_frame(ctx, pkt, (size_t)n, item.obs.obs.seq);
                } else if (clawx_buoy_parse_personality_cmd(pkt, (size_t)n, &ctx->openclaw_signer, &item.personality)) {
                    item.kind = IN_KIND_PERSONALITY;
                    item.urgent = false;
                    item.rx_mono_ms = mono_now_ms();
                    (void)push_inbox_item(ctx, &item);
                }
            } else if (pfds[i].fd == ctx->buoy_fd) {
                clawx_buoy_inbound_t in;
                inbound_item_t item;
                memset(&item, 0, sizeof(item));
                if (clawx_buoy_parse_inbound(&ctx->buoy_hub, pkt, (size_t)n, &in) == CLAWX_BUOY_OK &&
                    in.kind == CLAWX_BUOY_MSG_ACK) {
                    item.kind = IN_KIND_BUOY_ACK;
                    item.urgent = true;
                    item.ack_event_id = in.event_id;
                    item.ack_revision = in.revision;
                    item.rx_mono_ms = mono_now_ms();
                    (void)push_inbox_item(ctx, &item);
                } else if (verify_buoy_sensor_obs(ctx, pkt, (size_t)n, &item.obs)) {
                    char lmsg[160];
                    snprintf(lmsg, sizeof(lmsg), "obs_rx scope=buoy boot=%s seq=%" PRIu32 " temp_mc=%" PRId32 " q=%d",
                             item.obs.obs.boot_id, item.obs.obs.seq, item.obs.obs.temp_mc, (int)item.obs.obs.quality);
                    log_slog(ctx, CLAWX_SLOG_NET, SLOG2_INFO, ctx->eng.event_id, lmsg);
                    enqueue_telemetry_frame(ctx, pkt, (size_t)n, item.obs.obs.seq);
                } else if (clawx_buoy_parse_personality_cmd(pkt, (size_t)n, &ctx->openclaw_signer, &item.personality)) {
                    item.kind = IN_KIND_PERSONALITY;
                    item.urgent = false;
                    item.rx_mono_ms = mono_now_ms();
                    (void)push_inbox_item(ctx, &item);
                }
            }
        }
    }
    return NULL;
}

/* A slow upstream POST or qnx6 fsync must never serialize local UDP. */
static void *local_fanout_thread(void *arg) {
    daemon_ctx_t *ctx = (daemon_ctx_t *)arg;
    outbound_job_t batch[CLAWX_OUTQ_CAP];
    try_set_thread_prio(ctx, CLAWX_PRIO_NET, "local_fanout");
    for (;;) {
        size_t i, n;
        pthread_mutex_lock(&ctx->outq_mu);
        while (!ctx->local_count && !is_stopped(ctx)) {
            pthread_cond_wait(&ctx->local_cv, &ctx->outq_mu);
        }
        n = ctx->local_count;
        memcpy(batch, ctx->local_q, n * sizeof(batch[0]));
        ctx->local_count = 0;
        pthread_mutex_unlock(&ctx->outq_mu);
        if (!n) {
            return NULL;
        }
        for (i = 0; i < n; ++i) {
            clawx_output_t single = { .count = 1 };
            single.items[0] = batch[i].action;
            (void)clawx_buoy_dispatch_actions(ctx->buoy_fd, &ctx->buoy_hub, &single,
                                               batch[i].now_ms, batch[i].utc_iso);
        }
    }
}

/* Lowest-priority worker: optional light HTTP, disk sync and adapter push. */
static void *io_worker_thread(void *arg) {
    daemon_ctx_t *ctx = (daemon_ctx_t *)arg;

    try_set_thread_prio(ctx, CLAWX_PRIO_IO, "io_worker");

    while (!is_stopped(ctx)) {
        static telemetry_item_t telem_batch[CLAWX_TELEM_CAP];
        outbound_job_t batch[CLAWX_OUTQ_CAP];
        clawx_engine_t eng_snap;
        size_t n = 0;
        size_t tn = 0;
        bool sync_now = false;
        size_t i;

        pthread_mutex_lock(&ctx->outq_mu);
        if (ctx->outq_count == 0 && ctx->telem_count == 0 && !ctx->need_disk_sync && !is_stopped(ctx)) {
            struct timespec ts;
            if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
                ts.tv_sec += 1;
                (void)pthread_cond_timedwait(&ctx->outq_cv, &ctx->outq_mu, &ts);
            }
        }
        n = ctx->outq_count;
        if (n > 0) {
            memcpy(batch, ctx->outq, n * sizeof(batch[0]));
            ctx->outq_count = 0;
        }
        tn = ctx->telem_count;
        if (tn > 0) {
            memcpy(telem_batch, ctx->telem_q, tn * sizeof(telem_batch[0]));
            ctx->telem_count = 0;
        }
        eng_snap = ctx->eng_snapshot;
        sync_now = ctx->need_disk_sync;
        ctx->need_disk_sync = false;
        pthread_mutex_unlock(&ctx->outq_mu);

        if (tn > 0 && ctx->adapter_ip && ctx->adapter_port > 0) {
            for (i = 0; i < tn; ++i) {
                char fmsg[96];
                int hrc = clawx_outbox_post_json(
                    ctx->adapter_ip, ctx->adapter_port, "/ingest",
                    telem_batch[i].frame, telem_batch[i].len, 300
                );
                snprintf(fmsg, sizeof(fmsg), "obs_fwd seq=%" PRIu32 " http=%d", telem_batch[i].seq, hrc);
                log_slog(ctx, CLAWX_SLOG_IO, (hrc >= 200 && hrc < 300) ? SLOG2_INFO : SLOG2_WARNING, eng_snap.event_id, fmsg);
            }
        }

        for (i = 0; i < n; ++i) {
            uint32_t wire_rev = (batch[i].action.revision > 0) ? batch[i].action.revision : 1U;
            if (batch[i].action.kind == CLAWX_ACT_BUOY_ALERT ||
                batch[i].action.kind == CLAWX_ACT_BUOY_ACK_SYNC ||
                batch[i].action.kind == CLAWX_ACT_BUOY_CLEAR ||
                batch[i].action.kind == CLAWX_ACT_BUOY_UNAVAILABLE) {
                ctx->outbox.need_reconnect_snapshot = true;
            }
            if (batch[i].action.kind == CLAWX_ACT_LOCAL_ACTUATOR && ctx->light_enabled) {
                char cmd_id[64];
                char rcpt[CLAWX_LIGHT_MAX_MSG_BYTES + 1];
                clawx_light_result_t lres;
                memset(&lres, 0, sizeof(lres));
                rcpt[0] = '\0';
                snprintf(cmd_id, sizeof(cmd_id), "cmd-light-ev%" PRIu32 "-rev%" PRIu32 "-%" PRIu64,
                         batch[i].action.event_id, wire_rev, batch[i].now_ms);
                (void)clawx_light_apply_action(
                    &ctx->light_cfg, &ctx->light_st, &batch[i].action, cmd_id,
                    batch[i].now_ms, batch[i].utc_iso, &lres, rcpt, sizeof(rcpt)
                );
                if (rcpt[0] != '\0') {
                    (void)clawx_outbox_enqueue(
                        &ctx->outbox, batch[i].action.event_id, wire_rev,
                        false, rcpt, strlen(rcpt), NULL
                    );
                    sync_now = true;
                }
            }
            if (batch[i].action.kind == CLAWX_ACT_ESCALATE_UPSTREAM) {
                char esc_json[CLAWX_OUTBOX_MAX_MSG_BYTES + 1];
                char exp_utc[32];
                int elen;
                utc_offset_iso(exp_utc, sizeof(exp_utc), 300);
                elen = clawx_outbox_format_escalation_cmd(
                    esc_json,
                    sizeof(esc_json),
                    &ctx->outbox_signer,
                    &batch[i].action,
                    batch[i].now_ms,
                    batch[i].utc_iso,
                    exp_utc
                );
                if (elen > 0) {
                    (void)clawx_outbox_enqueue(
                        &ctx->outbox, batch[i].action.event_id, wire_rev,
                        true, esc_json, (size_t)elen, NULL
                    );
                    sync_now = true;
                }
            }
        }

        if (sync_now && ctx->outbox.storage_dir[0] != '\0') {
            (void)clawx_outbox_sync_disk(&ctx->outbox, &eng_snap);
        }
        if (ctx->adapter_ip && ctx->adapter_port > 0 &&
            ctx->outbox_signer.secret && ctx->outbox_signer.secret[0] != '\0') {
            char utc[32];
            size_t delivered_now = 0;
            uint32_t prev_4xx = ctx->outbox.dropped_permanent_4xx;
            uint32_t prev_sup = ctx->outbox.suppressed_obsolete_count;
            const char *in_ent = ctx->indoor_auth.entity_id ? ctx->indoor_auth.entity_id : "room.office.dht11";
            const char *out_ent = ctx->outdoor_auth.entity_id ? ctx->outdoor_auth.entity_id : "outdoor.halifax.downtown";

            utc_now_iso(utc, sizeof(utc));
            (void)clawx_outbox_flush_http(
                &ctx->outbox, &ctx->outbox_signer, &eng_snap,
                ctx->adapter_ip, ctx->adapter_port,
                in_ent, out_ent,
                mono_now_ms(), utc, 500, &delivered_now
            );
            /* Persist drained/suppressed/dead-lettered outbox progress so entries do not replay on reboot. */
            if (ctx->outbox.storage_dir[0] != '\0' &&
                (delivered_now > 0 ||
                 ctx->outbox.dropped_permanent_4xx != prev_4xx ||
                 ctx->outbox.suppressed_obsolete_count != prev_sup)) {
                (void)clawx_outbox_sync_disk(&ctx->outbox, &eng_snap);
            }
        }
    }
    return NULL;
}

/* Built-in QNX 8.0 target self-test proving delayed outdoor isolation, overload policy, and monotonic timers. */
static void *selftest_driver_thread(void *arg) {
    daemon_ctx_t *ctx = (daemon_ctx_t *)arg;
    struct timespec short_ts = {0, 20000000L};
    inbound_item_t item;
    int k;

    /* 1. Burst >CLAWX_INBOX_CAP non-urgent outdoor samples + 1 urgent hot indoor sample atomically
     *    before signaling so overload drop-oldest-non-urgent policy is verified deterministically. */
    pthread_mutex_lock(&ctx->inbox_mu);
    for (k = 0; k < CLAWX_INBOX_CAP + 4; ++k) {
        memset(&item, 0, sizeof(item));
        item.kind = IN_KIND_OBS;
        item.urgent = false;
        item.obs.is_outdoor = true;
        snprintf(item.obs.obs.boot_id, sizeof(item.obs.obs.boot_id), "wx-test");
        item.obs.obs.seq = (uint32_t)(k + 1);
        item.obs.obs.observed_ms = 1000;
        item.obs.sent_mono_ms = 1000;
        item.obs.obs.freshness_ttl_ms = 600000;
        item.obs.obs.temp_mc = 10500;
        item.obs.obs.quality = CLAWX_QUALITY_OK;
        push_inbox_locked(ctx, &item);
    }

    /* 2. Inject hot indoor observation -> must survive burst and trigger WARNING_1 immediately. */
    memset(&item, 0, sizeof(item));
    item.kind = IN_KIND_OBS;
    item.urgent = true;
    item.obs.is_outdoor = false;
    snprintf(item.obs.obs.boot_id, sizeof(item.obs.obs.boot_id), "esp-selftest");
    item.obs.obs.seq = 1;
    item.obs.obs.observed_ms = 2000;
    item.obs.sent_mono_ms = 2000;
    item.obs.obs.freshness_ttl_ms = 30000;
    item.obs.obs.temp_mc = 28000;
    item.obs.obs.quality = CLAWX_QUALITY_OK;
    push_inbox_locked(ctx, &item);
    pthread_mutex_unlock(&ctx->inbox_mu);

    (void)MsgSendPulse(ctx->coid, SIGEV_PULSE_PRIO_INHERIT, ctx->inbox_pulse_code, 0);

    /* Wait up to 500ms (QEMU-jitter-safe) for the real QNX CLOCK_MONOTONIC 50ms timer to fire. */
    for (k = 0; k < 25; ++k) {
        clawx_state_t st;
        uint32_t tf;
        (void)nanosleep(&short_ts, NULL);
        pthread_mutex_lock(&ctx->outq_mu);
        st = ctx->eng_snapshot.state;
        tf = ctx->snap_timer_fires;
        pthread_mutex_unlock(&ctx->outq_mu);
        if (st == CLAWX_STATE_WARNING_1_ESCALATED && tf >= 1) {
            break;
        }
    }

    (void)MsgSendPulse(ctx->coid, SIGEV_PULSE_PRIO_INHERIT, ctx->quit_pulse_code, 0);
    return NULL;
}

static void rearm_restored_timers(daemon_ctx_t *ctx) {
    uint64_t now_ms = mono_now_ms();
    if (ctx->eng.state == CLAWX_STATE_WARNING_1 ||
        ctx->eng.state == CLAWX_STATE_WARNING_1_ESCALATED) {
        ctx->eng.warn1_raised_ms = now_ms;
        arm_engine_timer(ctx, CLAWX_TIMER_WARN2_PERSIST, ctx->eng.event_id,
                         now_ms + ctx->eng.cfg.warn2_persist_ms, now_ms);
    }
    if (ctx->eng.state == CLAWX_STATE_WARNING_1 && !ctx->eng.acked) {
        ctx->eng.ack_deadline_ms = now_ms + ctx->eng.cfg.ack_window_ms;
        arm_engine_timer(ctx, CLAWX_TIMER_ACK_DEADLINE, ctx->eng.event_id,
                         ctx->eng.ack_deadline_ms, now_ms);
    }
}

static void usage(const char *prog) {
    fprintf(
        stderr,
        "Usage: %s [--selftest] [--state-dir DIR] [--boot-id ID] [--bind-ip IP]\n"
        "          [--sensor-port PORT] [--buoy-port PORT] [--buoy PEER@IP:PORT]\n"
        "          [--adapter-ip IP --adapter-port PORT]\n"
        "          [--light-backend hue|ha_local --light-ip IP --light-port PORT --light-target ID]\n"
        "          [--warn1-sustain-ms MS] [--ack-window-ms MS] [--warn2-sustain-ms MS] [--recovery-sustain-ms MS]\n"
        "Env secrets: CLAWX_INDOOR_SECRET, CLAWX_OUTDOOR_SECRET, CLAWX_BUOY_SECRET,\n"
        "             CLAWX_QNX_SECRET, CLAWX_LIGHT_TOKEN, CLAWX_LIGHT_HMAC_SECRET\n",
        prog
    );
}

int main(int argc, char **argv) {
    daemon_ctx_t *ctx = &g_daemon_ctx;
    resmgr_attr_t rattr;
    resmgr_connect_funcs_t connect_funcs;
    resmgr_io_funcs_t io_funcs;
    dispatch_context_t *ctp;
    struct sigaction sa;
    struct utsname uts;
    pthread_t net_tid, io_tid, self_tid, local_tid;
    const char *state_dir = CLAWX_DEFAULT_STATEDIR;
    const char *boot_id_arg = getenv("CLAWX_BOOT_ID");
    const char *bind_ip = "0.0.0.0";
    const char *light_backend_str = NULL;
    char default_boot_id[64];
    long warn1_sustain_override = -1;
    long ack_window_override = -1;
    long warn2_sustain_override = -1;
    long recovery_sustain_override = -1;
    uint16_t sensor_port = 0;
    uint16_t buoy_port = 0;
    bool selftest = false;
    bool loaded_durable = false;
    int chid;
    int i;
    size_t idx;

    memset(ctx, 0, sizeof(*ctx));
    ctx->coid = -1;
    ctx->attach_id = -1;
    ctx->sensor_fd = -1;
    ctx->buoy_fd = -1;
    (void)init_pi_mutex(&ctx->inbox_mu);
    (void)init_pi_mutex(&ctx->outq_mu);
    (void)init_mono_cond(&ctx->outq_cv);
    if (init_mono_cond(&ctx->local_cv) != 0) {
        return 1;
    }
    clawx_light_state_init(&ctx->light_st);

    /* Default peer/key identities (secrets loaded exclusively from environment variables). */
    ctx->indoor_auth.peer_id = getenv("CLAWX_INDOOR_PEER") ? getenv("CLAWX_INDOOR_PEER") : "sensor.office.dht11";
    ctx->indoor_auth.entity_id = getenv("CLAWX_INDOOR_ENTITY") ? getenv("CLAWX_INDOOR_ENTITY") : "room.office.dht11";
    ctx->indoor_auth.key_id = getenv("CLAWX_INDOOR_KEY_ID") ? getenv("CLAWX_INDOOR_KEY_ID") : "indoor-office";
    ctx->indoor_auth.secret = getenv("CLAWX_INDOOR_SECRET");

    ctx->outdoor_auth.peer_id = getenv("CLAWX_OUTDOOR_PEER") ? getenv("CLAWX_OUTDOOR_PEER") : "adapter.weather.halifax";
    ctx->outdoor_auth.entity_id = getenv("CLAWX_OUTDOOR_ENTITY") ? getenv("CLAWX_OUTDOOR_ENTITY") : "outdoor.halifax.downtown";
    ctx->outdoor_auth.key_id = getenv("CLAWX_OUTDOOR_KEY_ID") ? getenv("CLAWX_OUTDOOR_KEY_ID") : "outdoor-halifax";
    ctx->outdoor_auth.secret = getenv("CLAWX_OUTDOOR_SECRET");

    ctx->outbox_signer.peer_id = getenv("CLAWX_QNX_PEER") ? getenv("CLAWX_QNX_PEER") : "qnx.orchestrator";
    ctx->outbox_signer.key_id = getenv("CLAWX_QNX_KEY_ID") ? getenv("CLAWX_QNX_KEY_ID") : "qnx-orchestrator";
    ctx->outbox_signer.secret = getenv("CLAWX_QNX_SECRET");

    ctx->openclaw_signer.peer_id = getenv("CLAWX_OPENCLAW_PEER") ? getenv("CLAWX_OPENCLAW_PEER") : "adapter.openclaw";
    ctx->openclaw_signer.key_id = getenv("CLAWX_OPENCLAW_KEY_ID") ? getenv("CLAWX_OPENCLAW_KEY_ID") : "test-openclaw-adapter";
    ctx->openclaw_signer.secret = getenv("CLAWX_OPENCLAW_SECRET");

    ctx->light_cfg.peer_id = getenv("CLAWX_LIGHT_PEER") ? getenv("CLAWX_LIGHT_PEER") : "light.office.1";
    ctx->light_cfg.key_id = getenv("CLAWX_LIGHT_KEY_ID") ? getenv("CLAWX_LIGHT_KEY_ID") : "light-office";
    ctx->light_cfg.auth_token = getenv("CLAWX_LIGHT_TOKEN");
    ctx->light_cfg.hmac_secret = getenv("CLAWX_LIGHT_HMAC_SECRET");
    ctx->light_cfg.timeout_ms = 1500;
    ctx->light_cfg.max_retries = 1;
    ctx->light_cfg.backoff_ms = 100;

    for (i = 1; i < argc; ++i) {
        long val = 0;
        if (strcmp(argv[i], "--selftest") == 0) {
            selftest = true;
        } else if (strcmp(argv[i], "--state-dir") == 0 && i + 1 < argc) {
            state_dir = argv[++i];
        } else if (strcmp(argv[i], "--boot-id") == 0 && i + 1 < argc) {
            boot_id_arg = argv[++i];
        } else if (strcmp(argv[i], "--bind-ip") == 0 && i + 1 < argc) {
            bind_ip = argv[++i];
        } else if (strcmp(argv[i], "--sensor-port") == 0 && i + 1 < argc) {
            if (!parse_long_strict(argv[++i], 1, 65535, &val)) {
                fprintf(stderr, "invalid --sensor-port\n");
                return 2;
            }
            sensor_port = (uint16_t)val;
        } else if (strcmp(argv[i], "--buoy-port") == 0 && i + 1 < argc) {
            if (!parse_long_strict(argv[++i], 1, 65535, &val)) {
                fprintf(stderr, "invalid --buoy-port\n");
                return 2;
            }
            buoy_port = (uint16_t)val;
        } else if (strcmp(argv[i], "--buoy") == 0 && i + 1 < argc) {
            if (ctx->buoy_spec_count >= CLAWX_MAX_BUOYS ||
                !parse_buoy_spec(argv[++i], &ctx->buoy_specs[ctx->buoy_spec_count])) {
                fprintf(stderr, "invalid --buoy (expected PEER@IP:PORT, max %d)\n", CLAWX_MAX_BUOYS);
                return 2;
            }
            ctx->buoy_spec_count++;
        } else if (strcmp(argv[i], "--adapter-ip") == 0 && i + 1 < argc) {
            ctx->adapter_ip = argv[++i];
        } else if (strcmp(argv[i], "--adapter-port") == 0 && i + 1 < argc) {
            if (!parse_long_strict(argv[++i], 1, 65535, &val)) {
                fprintf(stderr, "invalid --adapter-port\n");
                return 2;
            }
            ctx->adapter_port = (uint16_t)val;
        } else if (strcmp(argv[i], "--light-backend") == 0 && i + 1 < argc) {
            light_backend_str = argv[++i];
        } else if (strcmp(argv[i], "--light-ip") == 0 && i + 1 < argc) {
            ctx->light_cfg.host_ip = argv[++i];
        } else if (strcmp(argv[i], "--light-port") == 0 && i + 1 < argc) {
            if (!parse_long_strict(argv[++i], 1, 65535, &val)) {
                fprintf(stderr, "invalid --light-port\n");
                return 2;
            }
            ctx->light_cfg.port = (uint16_t)val;
        } else if (strcmp(argv[i], "--light-target") == 0 && i + 1 < argc) {
            ctx->light_cfg.target_id = argv[++i];
        } else if (strcmp(argv[i], "--warn1-sustain-ms") == 0 && i + 1 < argc) {
            if (!parse_long_strict(argv[++i], 0, 600000, &val)) {
                fprintf(stderr, "invalid --warn1-sustain-ms\n");
                return 2;
            }
            warn1_sustain_override = val;
        } else if (strcmp(argv[i], "--ack-window-ms") == 0 && i + 1 < argc) {
            if (!parse_long_strict(argv[++i], 10, 600000, &val)) {
                fprintf(stderr, "invalid --ack-window-ms\n");
                return 2;
            }
            ack_window_override = val;
        } else if (strcmp(argv[i], "--warn2-sustain-ms") == 0 && i + 1 < argc) {
            if (!parse_long_strict(argv[++i], 0, 600000, &val)) {
                fprintf(stderr, "invalid --warn2-sustain-ms\n");
                return 2;
            }
            warn2_sustain_override = val;
        } else if (strcmp(argv[i], "--recovery-sustain-ms") == 0 && i + 1 < argc) {
            if (!parse_long_strict(argv[++i], 0, 600000, &val)) {
                fprintf(stderr, "invalid --recovery-sustain-ms\n");
                return 2;
            }
            recovery_sustain_override = val;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(argv[0]);
            return 0;
        } else {
            usage(argv[0]);
            return 2;
        }
    }

    if (light_backend_str != NULL) {
        if (strcmp(light_backend_str, "hue") == 0) {
            ctx->light_cfg.backend = CLAWX_LIGHT_BACKEND_HUE;
        } else if (strcmp(light_backend_str, "ha_local") == 0) {
            ctx->light_cfg.backend = CLAWX_LIGHT_BACKEND_HA_LOCAL;
        } else {
            fprintf(stderr, "invalid --light-backend (expected hue or ha_local)\n");
            return 2;
        }
        if (ctx->light_cfg.host_ip && ctx->light_cfg.port > 0 &&
            ctx->light_cfg.target_id && ctx->light_cfg.auth_token && ctx->light_cfg.auth_token[0] != '\0') {
            ctx->light_enabled = true;
        } else {
            fprintf(stderr, "light backend configured without host/port/target/CLAWX_LIGHT_TOKEN\n");
            return 2;
        }
    }

    /* Always initialize durable outbox with safe defaults even when --state-dir is omitted. */
    if (!boot_id_arg || boot_id_arg[0] == '\0') {
        snprintf(default_boot_id, sizeof(default_boot_id), "qnx-boot-%ld-%ld", (long)getpid(), (long)time(NULL));
        boot_id_arg = default_boot_id;
    }
    clawx_outbox_init(&ctx->outbox, state_dir, boot_id_arg, 0);

    /* Configure Buoy hub peers if requested. */
    if (ctx->buoy_spec_count > 0) {
        clawx_qnx_signer_t qsig;
        const char *buoy_key = getenv("CLAWX_BUOY_KEY_ID") ? getenv("CLAWX_BUOY_KEY_ID") : "buoy-office";
        const char *buoy_secret = getenv("CLAWX_BUOY_SECRET");
        qsig.peer_id = ctx->outbox_signer.peer_id;
        qsig.key_id = ctx->outbox_signer.key_id;
        qsig.secret = ctx->outbox_signer.secret;
        clawx_buoy_hub_init(&ctx->buoy_hub, &qsig);
        for (idx = 0; idx < ctx->buoy_spec_count; ++idx) {
            (void)clawx_buoy_hub_add(
                &ctx->buoy_hub,
                ctx->buoy_specs[idx].peer_id,
                ctx->buoy_specs[idx].entity_id,
                buoy_key,
                buoy_secret,
                ctx->buoy_specs[idx].ip,
                ctx->buoy_specs[idx].port
            );
        }
    }

    /* Bind optional live UDP sockets off the rule path. */
    if (!selftest && sensor_port > 0) {
        ctx->sensor_fd = clawx_udp_bind(bind_ip, sensor_port, NULL);
        if (ctx->sensor_fd < 0) {
            perror("clawx_udp_bind(sensor)");
            return 1;
        }
    }
    if (!selftest && buoy_port > 0) {
        ctx->buoy_fd = clawx_udp_bind(bind_ip, buoy_port, NULL);
        if (ctx->buoy_fd < 0) {
            perror("clawx_udp_bind(buoy)");
            if (ctx->sensor_fd >= 0) {
                close(ctx->sensor_fd);
            }
            return 1;
        }
    }

    {
        slog2_buffer_set_config_t scfg;
        memset(&scfg, 0, sizeof(scfg));
        scfg.buffer_set_name = "clawx_daemon";
        scfg.num_buffers = 1;
        scfg.verbosity_level = SLOG2_INFO;
        scfg.buffer_config[0].buffer_name = "rule";
        scfg.buffer_config[0].num_pages = 2;
        (void)slog2_register(&scfg, &ctx->slog_buf, 0);
    }

    {
        clawx_config_t cfg = clawx_default_config();
        if (selftest) {
            cfg.warn1_sustain_ms = 0;
            cfg.ack_window_ms = 50;
            cfg.warn2_persist_ms = 5000;
        }
        if (warn1_sustain_override >= 0) {
            cfg.warn1_sustain_ms = (uint64_t)warn1_sustain_override;
        }
        if (ack_window_override >= 0) {
            cfg.ack_window_ms = (uint64_t)ack_window_override;
        }
        if (warn2_sustain_override >= 0) {
            cfg.warn2_sustain_ms = (uint64_t)warn2_sustain_override;
        }
        if (recovery_sustain_override >= 0) {
            cfg.recovery_sustain_ms = (uint64_t)recovery_sustain_override;
        }
        clawx_engine_init(&ctx->eng, &cfg);
    }

    if (!selftest && ctx->outbox.storage_dir[0] != '\0') {
        if (clawx_outbox_load(&ctx->outbox, &ctx->eng, NULL) == CLAWX_OUTBOX_OK) {
            loaded_durable = true;
        }
    }
    ctx->eng_snapshot = ctx->eng;

    /* Keep rule dispatch at its configured priority even after low-priority client IPC. */
    chid = ChannelCreate(_NTO_CHF_FIXED_PRIORITY | _NTO_CHF_UNBLOCK | _NTO_CHF_DISCONNECT);
    if (chid == -1) {
        perror("ChannelCreate");
        return 1;
    }
    ctx->dpp = dispatch_create_channel(chid, DISPATCH_FLAG_NOLOCK);
    if (!ctx->dpp) {
        perror("dispatch_create_channel");
        return 1;
    }

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read = dev_io_read;
    io_funcs.write = dev_io_write;
    io_funcs.unblock = dev_io_unblock;
    iofunc_attr_init(&ctx->dev_attr, S_IFCHR | 0660, NULL, NULL);

    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max = 1;
    rattr.msg_max_size = CLAWX_MAX_MSG_BYTES;

    ctx->attach_id = resmgr_attach(ctx->dpp, &rattr, CLAWX_DEV_PATH, _FTYPE_ANY, 0, &connect_funcs, &io_funcs, &ctx->dev_attr);
    if (ctx->attach_id != -1) {
        ctx->attached_global = true;
    } else {
        rattr.flags |= RESMGR_FLAG_ATTACH_LOCAL;
        ctx->attach_id = resmgr_attach(ctx->dpp, &rattr, NULL, _FTYPE_ANY, 0, &connect_funcs, &io_funcs, &ctx->dev_attr);
        if (ctx->attach_id == -1) {
            perror("resmgr_attach");
            return 1;
        }
    }

    ctx->inbox_pulse_code = pulse_attach(ctx->dpp, MSG_FLAG_ALLOC_PULSE, 0, on_inbox_pulse, ctx);
    ctx->quit_pulse_code = pulse_attach(ctx->dpp, MSG_FLAG_ALLOC_PULSE, 0, on_quit_pulse, ctx);
    for (idx = 1; idx < CLAWX_TIMER_SLOTS; ++idx) {
        ctx->timer_pulse_codes[idx] = pulse_attach(ctx->dpp, MSG_FLAG_ALLOC_PULSE, 0, on_timer_pulse, ctx);
    }
    ctx->coid = message_connect(ctx->dpp, MSG_FLAG_SIDE_CHANNEL);
    if (ctx->coid == -1) {
        perror("message_connect");
        return 1;
    }

    if (loaded_durable) {
        rearm_restored_timers(ctx);
        publish_engine_snapshot(ctx, true);
    }

    g_ctx = ctx;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_IGN;
    sigemptyset(&sa.sa_mask);
    (void)sigaction(SIGPIPE, &sa, NULL);
    sa.sa_handler = on_term_signal;
    (void)sigaction(SIGINT, &sa, NULL);
    (void)sigaction(SIGTERM, &sa, NULL);

    try_set_thread_prio(ctx, CLAWX_PRIO_RULE, "rule_dispatch");

    if (pthread_create(&io_tid, NULL, io_worker_thread, ctx) != 0) {
        perror("pthread_create(io_worker)");
        return 1;
    }
    if (selftest) {
        if (pthread_create(&self_tid, NULL, selftest_driver_thread, ctx) != 0) {
            perror("pthread_create(selftest)");
            return 1;
        }
    } else {
        if (pthread_create(&local_tid, NULL, local_fanout_thread, ctx) != 0) {
            perror("pthread_create(local_fanout)");
            return 1;
        }
        if (pthread_create(&net_tid, NULL, net_ingress_thread, ctx) != 0) {
            perror("pthread_create(net_ingress)");
            return 1;
        }
    }

    ctp = dispatch_context_alloc(ctx->dpp);
    if (!ctp) {
        perror("dispatch_context_alloc");
        return 1;
    }

    while (!is_stopped(ctx)) {
        if (dispatch_block(ctp) == NULL) {
            if (errno == EINTR) {
                continue;
            }
            perror("dispatch_block");
            break;
        }
        (void)dispatch_handler(ctp);
    }

    request_stop(ctx);
    pthread_mutex_lock(&ctx->outq_mu);
    pthread_cond_signal(&ctx->local_cv);
    pthread_cond_signal(&ctx->outq_cv);
    pthread_mutex_unlock(&ctx->outq_mu);

    if (selftest) {
        (void)pthread_join(self_tid, NULL);
    } else {
        (void)pthread_join(net_tid, NULL);
        (void)pthread_join(local_tid, NULL);
    }
    (void)pthread_join(io_tid, NULL);

    if (ctx->sensor_fd >= 0) {
        close(ctx->sensor_fd);
    }
    if (ctx->buoy_fd >= 0) {
        close(ctx->buoy_fd);
    }
    for (idx = 1; idx < CLAWX_TIMER_SLOTS; ++idx) {
        disarm_engine_timer(ctx, (clawx_timer_kind_t)idx);
        if (ctx->timer_created[idx]) {
            (void)timer_delete(ctx->timers[idx]);
        }
    }
    dispatch_context_free(ctp);
    ConnectDetach(ctx->coid);
    resmgr_detach(ctx->dpp, ctx->attach_id, 0);
    dispatch_destroy(ctx->dpp);

    if (selftest) {
        memset(&uts, 0, sizeof(uts));
        (void)uname(&uts);
        printf("os=%s %s %s %s\n", uts.sysname, uts.release, uts.version, uts.machine);
        printf("resmgr_path=%s\n", ctx->attached_global ? CLAWX_DEV_PATH : "local_private");
        printf("final_state=%s\n", state_label(ctx->eng.state));
        printf("final_classification=%s\n", class_label(ctx->eng.classification));
        printf("eval_count=%" PRIu64 "\n", ctx->eval_count);
        printf("eval_max_us=%" PRIu64 "\n", ctx->eval_max_us);
        printf("timer_fires=%" PRIu32 "\n", ctx->timer_fires);
        printf("dropped_inbound=%" PRIu32 "\n", ctx->dropped_inbound);
        printf("target_caveat=QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT\n");

        if (ctx->eng.state != CLAWX_STATE_WARNING_1_ESCALATED ||
            ctx->timer_fires < 1 ||
            ctx->dropped_inbound < 4) {
            fprintf(stderr, "FAIL: clawx_daemon selftest expected WARNING_1_ESCALATED, timer_fires>=1, dropped_inbound>=4\n");
            return 1;
        }
        printf("OK: QNX 8.0 /dev/clawx IPC rule daemon selftest passed\n");
    }
    return 0;
}
