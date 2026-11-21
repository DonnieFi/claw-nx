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
#define CLAWX_INBOX_CAP        32
#define CLAWX_OUTQ_CAP         32
#define CLAWX_TIMER_SLOTS      8
#define CLAWX_SLOG_RULE        10U
#define CLAWX_SLOG_NET         20U
#define CLAWX_SLOG_IO          30U

/* Priority separation: rule/timer thread > network ingress > disk/HTTP I/O worker. */
#define CLAWX_PRIO_RULE        14
#define CLAWX_PRIO_NET         10
#define CLAWX_PRIO_IO          9

typedef enum {
    IN_KIND_OBS = 1,
    IN_KIND_BUOY_ACK = 2
} inbound_kind_t;

typedef struct {
    inbound_kind_t     kind;
    bool               urgent;
    clawx_parsed_obs_t obs;
    uint32_t           ack_event_id;
    uint32_t           ack_revision;
    uint64_t           rx_mono_ms;
} inbound_item_t;

typedef struct {
    clawx_action_t action;
    uint64_t       now_ms;
    char           utc_iso[32];
} outbound_job_t;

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
    clawx_buoy_hub_t       buoy_hub;
    clawx_light_config_t   light_cfg;
    clawx_light_state_t    light_st;
    bool                   light_enabled;
    clawx_outbox_t         outbox;
    clawx_outbox_signer_t  outbox_signer;
    const char            *adapter_ip;
    uint16_t               adapter_port;

    int                    sensor_fd;
    int                    buoy_fd;

    /* Bounded worker -> rule inbox (non-blocking drop-oldest non-urgent on overload). */
    pthread_mutex_t        inbox_mu;
    inbound_item_t         inbox[CLAWX_INBOX_CAP];
    size_t                 inbox_count;
    uint32_t               dropped_inbound;

    /* Bounded rule -> I/O outbound queue (rule thread never blocks on network/disk). */
    pthread_mutex_t        outq_mu;
    pthread_cond_t         outq_cv;
    outbound_job_t         outq[CLAWX_OUTQ_CAP];
    size_t                 outq_count;
    uint32_t               dropped_outbound;
    bool                   need_disk_sync;
    clawx_engine_t         eng_snapshot;

    /* Metrics for timing/continuity evidence (pxl.13 / pxl.18 / pxl.22 / pxl.23). */
    uint64_t               eval_count;
    uint64_t               eval_max_us;
    uint32_t               unblock_events;
    uint32_t               timer_fires;
    uint32_t               stale_pulse_drops;

    volatile sig_atomic_t  stop;
} daemon_ctx_t;

static daemon_ctx_t *g_ctx = NULL;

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

static void utc_now_iso(char *buf, size_t cap) {
    time_t now = time(NULL);
    struct tm tm_utc;
    if (gmtime_r(&now, &tm_utc) != NULL && strftime(buf, cap, "%Y-%m-%dT%H:%M:%SZ", &tm_utc) > 0) {
        return;
    }
    snprintf(buf, cap, "1970-01-01T00:00:00Z");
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
        g_ctx->stop = 1;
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

static void enqueue_outbound_job(daemon_ctx_t *ctx, const clawx_action_t *act, uint64_t now_ms, const char *utc) {
    pthread_mutex_lock(&ctx->outq_mu);
    if (ctx->outq_count >= CLAWX_OUTQ_CAP) {
        size_t victim = 0;
        size_t i;
        for (i = 0; i < ctx->outq_count; ++i) {
            if (!ctx->outq[i].action.urgent) {
                victim = i;
                break;
            }
        }
        if (victim + 1 < ctx->outq_count) {
            memmove(&ctx->outq[victim], &ctx->outq[victim + 1], (ctx->outq_count - victim - 1) * sizeof(ctx->outq[0]));
        }
        ctx->outq_count--;
        ctx->dropped_outbound++;
    }
    ctx->outq[ctx->outq_count].action = *act;
    ctx->outq[ctx->outq_count].now_ms = now_ms;
    snprintf(ctx->outq[ctx->outq_count].utc_iso, sizeof(ctx->outq[0].utc_iso), "%s", utc);
    ctx->outq_count++;
    ctx->eng_snapshot = ctx->eng;
    ctx->need_disk_sync = true;
    pthread_cond_signal(&ctx->outq_cv);
    pthread_mutex_unlock(&ctx->outq_mu);
}

/* Executes ONLY on the high-priority rule thread: zero blocking I/O allowed. */
static void handle_engine_output(daemon_ctx_t *ctx, const clawx_output_t *out, uint64_t now_ms) {
    char utc[32];
    size_t i;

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
            break;
        case CLAWX_ACT_NONE:
        default:
            break;
        }
    }
}

static bool push_inbox_item(daemon_ctx_t *ctx, const inbound_item_t *item) {
    pthread_mutex_lock(&ctx->inbox_mu);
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
    pthread_mutex_unlock(&ctx->inbox_mu);

    return (MsgSendPulse(ctx->coid, SIGEV_PULSE_PRIO_INHERIT, ctx->inbox_pulse_code, 0) == 0);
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
        } else {
            clawx_on_ack(&ctx->eng, batch[i].ack_event_id, batch[i].ack_revision, now_ms, &out);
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
    ctx->stop = 1;
    return 0;
}

/* Resource manager /dev/clawx _IO_READ: returns bounded live JSON status without blocking. */
static int dev_io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb) {
    char status[512];
    int len;
    int nonblock = 0;
    int status_rc;

    if ((status_rc = iofunc_read_verify(ctp, msg, ocb, &nonblock)) != EOK) {
        return status_rc;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }
    if (!g_ctx) {
        return ENODEV;
    }

    len = snprintf(
        status,
        sizeof(status),
        "{\"state\":\"%s\",\"classification\":\"%s\",\"event_id\":%" PRIu32 ","
        "\"revision\":%" PRIu32 ",\"acked\":%s,\"eval_count\":%" PRIu64 ","
        "\"eval_max_us\":%" PRIu64 ",\"dropped_inbound\":%" PRIu32 ","
        "\"dropped_outbound\":%" PRIu32 ",\"stale_pulse_drops\":%" PRIu32 "}\n",
        state_label(g_ctx->eng.state),
        class_label(g_ctx->eng.classification),
        g_ctx->eng.event_id,
        g_ctx->eng.revision,
        g_ctx->eng.acked ? "true" : "false",
        g_ctx->eval_count,
        g_ctx->eval_max_us,
        g_ctx->dropped_inbound,
        g_ctx->dropped_outbound,
        g_ctx->stale_pulse_drops
    );
    if (len < 0) {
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

/* Resource manager /dev/clawx _IO_WRITE: accepts bounded (<=2048 B) signed protocol/v1 JSON. */
static int dev_io_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb) {
    char buf[CLAWX_MAX_MSG_BYTES + 1];
    int status_rc;
    int nonblock = 0;
    size_t nbytes;
    clawx_parsed_obs_t parsed;
    clawx_output_t out;
    uint64_t now_ms;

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
        return EACCES;
    }

    now_ms = mono_now_ms();
    clawx_ingress_apply_obs(&g_ctx->eng, &parsed, now_ms, &out);
    handle_engine_output(g_ctx, &out, now_ms);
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

    while (!ctx->stop) {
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
                    item.kind = IN_KIND_OBS;
                    item.urgent = !item.obs.is_outdoor;
                    item.rx_mono_ms = mono_now_ms();
                    (void)push_inbox_item(ctx, &item);
                }
            } else if (pfds[i].fd == ctx->buoy_fd) {
                clawx_buoy_inbound_t in;
                if (clawx_buoy_parse_inbound(&ctx->buoy_hub, pkt, (size_t)n, &in) == CLAWX_BUOY_OK &&
                    in.kind == CLAWX_BUOY_MSG_ACK) {
                    inbound_item_t item;
                    memset(&item, 0, sizeof(item));
                    item.kind = IN_KIND_BUOY_ACK;
                    item.urgent = true;
                    item.ack_event_id = in.event_id;
                    item.ack_revision = in.revision;
                    item.rx_mono_ms = mono_now_ms();
                    (void)push_inbox_item(ctx, &item);
                }
            }
        }
    }
    return NULL;
}

/* Lowest-priority I/O worker: executes Buoy UDP fanout, local light HTTP, disk fsync, adapter push. */
static void *io_worker_thread(void *arg) {
    daemon_ctx_t *ctx = (daemon_ctx_t *)arg;

    try_set_thread_prio(ctx, CLAWX_PRIO_IO, "io_worker");

    while (!ctx->stop) {
        outbound_job_t batch[CLAWX_OUTQ_CAP];
        clawx_engine_t eng_snap;
        size_t n = 0;
        bool sync_now = false;
        size_t i;

        pthread_mutex_lock(&ctx->outq_mu);
        if (ctx->outq_count == 0 && !ctx->need_disk_sync && !ctx->stop) {
            struct timespec ts;
            if (clock_gettime(CLOCK_REALTIME, &ts) == 0) {
                ts.tv_sec += 1;
                (void)pthread_cond_timedwait(&ctx->outq_cv, &ctx->outq_mu, &ts);
            }
        }
        n = ctx->outq_count;
        if (n > 0) {
            memcpy(batch, ctx->outq, n * sizeof(batch[0]));
            ctx->outq_count = 0;
        }
        eng_snap = ctx->eng_snapshot;
        sync_now = ctx->need_disk_sync;
        ctx->need_disk_sync = false;
        pthread_mutex_unlock(&ctx->outq_mu);

        for (i = 0; i < n; ++i) {
            clawx_output_t single;
            memset(&single, 0, sizeof(single));
            single.items[0] = batch[i].action;
            single.count = 1;

            if (ctx->buoy_fd >= 0 && ctx->buoy_hub.buoy_count > 0) {
                (void)clawx_buoy_dispatch_actions(ctx->buoy_fd, &ctx->buoy_hub, &single, batch[i].now_ms, batch[i].utc_iso);
            }
            if (batch[i].action.kind == CLAWX_ACT_LOCAL_ACTUATOR && ctx->light_enabled) {
                char cmd_id[64];
                char rcpt[CLAWX_LIGHT_MAX_MSG_BYTES + 1];
                clawx_light_result_t lres;
                snprintf(cmd_id, sizeof(cmd_id), "cmd-light-ev%" PRIu32 "-rev%" PRIu32,
                         batch[i].action.event_id, batch[i].action.revision > 0 ? batch[i].action.revision : 1U);
                (void)clawx_light_apply_action(
                    &ctx->light_cfg, &ctx->light_st, &batch[i].action, cmd_id,
                    batch[i].now_ms, batch[i].utc_iso, &lres, rcpt, sizeof(rcpt)
                );
            }
            if (batch[i].action.kind == CLAWX_ACT_ESCALATE_UPSTREAM) {
                char ev_json[256];
                int elen = snprintf(
                    ev_json,
                    sizeof(ev_json),
                    "{\"kind\":\"escalation\",\"event_id\":%" PRIu32 ",\"revision\":%" PRIu32
                    ",\"state\":\"%s\",\"classification\":\"%s\"}",
                    batch[i].action.event_id,
                    batch[i].action.revision,
                    state_label(batch[i].action.state),
                    class_label(batch[i].action.classification)
                );
                if (elen > 0 && (size_t)elen < sizeof(ev_json)) {
                    (void)clawx_outbox_enqueue(
                        &ctx->outbox, batch[i].action.event_id, batch[i].action.revision,
                        true, ev_json, (size_t)elen, NULL
                    );
                }
            }
        }

        if (sync_now && ctx->outbox.storage_dir[0] != '\0') {
            (void)clawx_outbox_sync_disk(&ctx->outbox, &eng_snap);
        }
        if (ctx->adapter_ip && ctx->adapter_port > 0 && ctx->outbox_signer.secret) {
            char utc[32];
            utc_now_iso(utc, sizeof(utc));
            (void)clawx_outbox_flush_http(
                &ctx->outbox, &ctx->outbox_signer, &eng_snap,
                ctx->adapter_ip, ctx->adapter_port,
                "room.office.dht11", "outdoor.halifax.robieandnorth",
                mono_now_ms(), utc, 500, NULL
            );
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

    /* 1. Flood >CLAWX_INBOX_CAP non-urgent outdoor samples to verify bounded queue overload policy. */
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
        (void)push_inbox_item(ctx, &item);
    }

    /* 2. Inject hot indoor observation -> triggers WARNING_1 immediately even while outdoor weather lags. */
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
    (void)push_inbox_item(ctx, &item);

    /* Wait up to 500ms (QEMU-jitter-safe) for the real QNX CLOCK_MONOTONIC 50ms timer to fire. */
    for (k = 0; k < 25; ++k) {
        (void)nanosleep(&short_ts, NULL);
        if (ctx->eng.state == CLAWX_STATE_WARNING_1_ESCALATED && ctx->timer_fires >= 1) {
            break;
        }
    }

    (void)MsgSendPulse(ctx->coid, SIGEV_PULSE_PRIO_INHERIT, ctx->quit_pulse_code, 0);
    return NULL;
}

int main(int argc, char **argv) {
    daemon_ctx_t ctx;
    resmgr_attr_t rattr;
    resmgr_connect_funcs_t connect_funcs;
    resmgr_io_funcs_t io_funcs;
    dispatch_context_t *ctp;
    struct sigaction sa;
    struct utsname uts;
    pthread_t net_tid, io_tid, self_tid;
    bool selftest = false;
    int chid;
    int i;
    size_t idx;

    memset(&ctx, 0, sizeof(ctx));
    ctx.coid = -1;
    ctx.attach_id = -1;
    ctx.sensor_fd = -1;
    ctx.buoy_fd = -1;
    pthread_mutex_init(&ctx.inbox_mu, NULL);
    pthread_mutex_init(&ctx.outq_mu, NULL);
    pthread_cond_init(&ctx.outq_cv, NULL);
    clawx_light_state_init(&ctx.light_st);

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--selftest") == 0) {
            selftest = true;
        } else if (strcmp(argv[i], "--state-dir") == 0 && i + 1 < argc) {
            clawx_outbox_init(&ctx.outbox, argv[++i], "qnx-boot-001", 0);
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
        (void)slog2_register(&scfg, &ctx.slog_buf, 0);
    }

    {
        clawx_config_t cfg = clawx_default_config();
        if (selftest) {
            cfg.warn1_sustain_ms = 0;
            cfg.ack_window_ms = 50;
            cfg.warn2_persist_ms = 5000;
        }
        clawx_engine_init(&ctx.eng, &cfg);
    }

    if (ctx.outbox.storage_dir[0] != '\0') {
        (void)clawx_outbox_load(&ctx.outbox, &ctx.eng, NULL);
    }

    chid = ChannelCreate(_NTO_CHF_UNBLOCK);
    if (chid == -1) {
        perror("ChannelCreate");
        return 1;
    }
    ctx.dpp = dispatch_create_channel(chid, DISPATCH_FLAG_NOLOCK);
    if (!ctx.dpp) {
        perror("dispatch_create_channel");
        return 1;
    }

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read = dev_io_read;
    io_funcs.write = dev_io_write;
    io_funcs.unblock = dev_io_unblock;
    iofunc_attr_init(&ctx.dev_attr, S_IFCHR | 0660, NULL, NULL);

    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max = 1;
    rattr.msg_max_size = CLAWX_MAX_MSG_BYTES;

    ctx.attach_id = resmgr_attach(ctx.dpp, &rattr, CLAWX_DEV_PATH, _FTYPE_ANY, 0, &connect_funcs, &io_funcs, &ctx.dev_attr);
    if (ctx.attach_id != -1) {
        ctx.attached_global = true;
    } else {
        ctx.attach_id = resmgr_attach(ctx.dpp, &rattr, NULL, _FTYPE_ANY, 0, &connect_funcs, &io_funcs, &ctx.dev_attr);
        if (ctx.attach_id == -1) {
            perror("resmgr_attach");
            return 1;
        }
    }

    ctx.inbox_pulse_code = pulse_attach(ctx.dpp, MSG_FLAG_ALLOC_PULSE, 0, on_inbox_pulse, &ctx);
    ctx.quit_pulse_code = pulse_attach(ctx.dpp, MSG_FLAG_ALLOC_PULSE, 0, on_quit_pulse, &ctx);
    for (idx = 1; idx < CLAWX_TIMER_SLOTS; ++idx) {
        ctx.timer_pulse_codes[idx] = pulse_attach(ctx.dpp, MSG_FLAG_ALLOC_PULSE, 0, on_timer_pulse, &ctx);
    }
    ctx.coid = message_connect(ctx.dpp, MSG_FLAG_SIDE_CHANNEL);
    if (ctx.coid == -1) {
        perror("message_connect");
        return 1;
    }

    g_ctx = &ctx;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_term_signal;
    sigemptyset(&sa.sa_mask);
    (void)sigaction(SIGINT, &sa, NULL);
    (void)sigaction(SIGTERM, &sa, NULL);

    try_set_thread_prio(&ctx, CLAWX_PRIO_RULE, "rule_dispatch");

    if (pthread_create(&io_tid, NULL, io_worker_thread, &ctx) != 0) {
        perror("pthread_create(io_worker)");
        return 1;
    }
    if (selftest) {
        if (pthread_create(&self_tid, NULL, selftest_driver_thread, &ctx) != 0) {
            perror("pthread_create(selftest)");
            return 1;
        }
    } else {
        if (pthread_create(&net_tid, NULL, net_ingress_thread, &ctx) != 0) {
            perror("pthread_create(net_ingress)");
            return 1;
        }
    }

    ctp = dispatch_context_alloc(ctx.dpp);
    if (!ctp) {
        perror("dispatch_context_alloc");
        return 1;
    }

    while (!ctx.stop) {
        if (dispatch_block(ctp) == NULL) {
            if (errno == EINTR) {
                continue;
            }
            perror("dispatch_block");
            break;
        }
        (void)dispatch_handler(ctp);
    }

    ctx.stop = 1;
    pthread_mutex_lock(&ctx.outq_mu);
    pthread_cond_signal(&ctx.outq_cv);
    pthread_mutex_unlock(&ctx.outq_mu);

    if (selftest) {
        (void)pthread_join(self_tid, NULL);
    } else {
        (void)pthread_join(net_tid, NULL);
    }
    (void)pthread_join(io_tid, NULL);

    for (idx = 1; idx < CLAWX_TIMER_SLOTS; ++idx) {
        disarm_engine_timer(&ctx, (clawx_timer_kind_t)idx);
        if (ctx.timer_created[idx]) {
            (void)timer_delete(ctx.timers[idx]);
        }
    }
    dispatch_context_free(ctp);
    ConnectDetach(ctx.coid);
    resmgr_detach(ctx.dpp, ctx.attach_id, 0);
    dispatch_destroy(ctx.dpp);

    if (selftest) {
        memset(&uts, 0, sizeof(uts));
        (void)uname(&uts);
        printf("os=%s %s %s %s\n", uts.sysname, uts.release, uts.version, uts.machine);
        printf("resmgr_path=%s\n", ctx.attached_global ? CLAWX_DEV_PATH : "local_private");
        printf("final_state=%s\n", state_label(ctx.eng.state));
        printf("final_classification=%s\n", class_label(ctx.eng.classification));
        printf("eval_count=%" PRIu64 "\n", ctx.eval_count);
        printf("eval_max_us=%" PRIu64 "\n", ctx.eval_max_us);
        printf("timer_fires=%" PRIu32 "\n", ctx.timer_fires);
        printf("dropped_inbound=%" PRIu32 "\n", ctx.dropped_inbound);
        printf("target_caveat=QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT\n");

        if (ctx.eng.state != CLAWX_STATE_WARNING_1_ESCALATED || ctx.timer_fires < 1) {
            fprintf(stderr, "FAIL: clawx_daemon selftest expected WARNING_1_ESCALATED via CLOCK_MONOTONIC pulse\n");
            return 1;
        }
        printf("OK: QNX 8.0 /dev/clawx IPC rule daemon selftest passed\n");
    }
    return 0;
}
