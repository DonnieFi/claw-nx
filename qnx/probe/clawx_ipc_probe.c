#if !defined(__QNX__)
#error "clawx_ipc_probe.c targets QNX 8.0 (__QNX__)"
#endif

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>
#include <sys/slog2.h>
#include <sys/utsname.h>
#include <time.h>

#include "clawx_engine.h"

#define PROBE_PATH "/dev/clawx_probe"
#define PROBE_DEADLINE_MS 50U
#define PROOF2_DEADLINE_MS 500U

typedef struct {
    dispatch_t     *dpp;
    int             coid;
    int             deadline_code;
    int             ack_code;
    int             quit_code;
    timer_t         deadline_tid;
    bool            timer_created;
    slog2_buffer_t  slog_buf;

    clawx_engine_t  eng;
    uint64_t        arm_ns;
    uint64_t        fire_ns;
    int             proof1_passed;
    int             proof2_acked;
    int             proof2_stale_drops;
    int             proof2_false_escalations;
    int             done;
    int             failed;
} probe_ctx_t;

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

static void log_event(probe_ctx_t *ctx, uint16_t code, uint8_t sev, const char *msg, uint32_t ev_id) {
    if (ctx->slog_buf != NULL) {
        (void)slog2f(ctx->slog_buf, code, sev, "event_id=%" PRIu32 " %s", ev_id, msg);
    }
}

static int disarm_deadline_timer(probe_ctx_t *ctx) {
    struct itimerspec zero;
    if (!ctx->timer_created) {
        return 0;
    }
    memset(&zero, 0, sizeof(zero));
    return timer_settime(ctx->deadline_tid, 0, &zero, NULL);
}

static int arm_deadline_timer(probe_ctx_t *ctx, uint32_t event_id, uint32_t delay_ms) {
    struct sigevent ev;
    struct itimerspec its;

    if (ctx->timer_created) {
        timer_delete(ctx->deadline_tid);
        ctx->timer_created = false;
    }

    SIGEV_PULSE_INT_INIT(&ev, ctx->coid, SIGEV_PULSE_PRIO_INHERIT, ctx->deadline_code, (int)event_id);
    if (timer_create(CLOCK_MONOTONIC, &ev, &ctx->deadline_tid) != 0) {
        perror("timer_create");
        return -1;
    }
    ctx->timer_created = true;

    memset(&its, 0, sizeof(its));
    its.it_value.tv_sec = (time_t)(delay_ms / 1000U);
    its.it_value.tv_nsec = (long)((delay_ms % 1000U) * 1000000UL);
    ctx->arm_ns = mono_now_ns();
    if (timer_settime(ctx->deadline_tid, 0, &its, NULL) != 0) {
        perror("timer_settime");
        return -1;
    }
    return 0;
}

static void start_proof2(probe_ctx_t *ctx) {
    clawx_output_t out;
    clawx_obs_t obs;
    uint64_t now_ms = mono_now_ms();

    /* Recover event 1 cleanly, then raise event 2 for ack cancellation + stale-pulse test. */
    memset(&obs, 0, sizeof(obs));
    snprintf(obs.boot_id, sizeof(obs.boot_id), "probe-indoor");
    obs.seq = 2;
    obs.observed_ms = now_ms;
    obs.freshness_ttl_ms = 30000;
    obs.temp_mc = 24000;
    obs.quality = CLAWX_QUALITY_OK;
    clawx_on_indoor_obs(&ctx->eng, &obs, now_ms, &out);
    if (ctx->eng.state != CLAWX_STATE_NORMAL) {
        fprintf(stderr, "proof2 setup failed: expected NORMAL after recovery\n");
        ctx->failed = 1;
        ctx->done = 1;
        return;
    }

    obs.seq = 3;
    obs.temp_mc = 28000;
    clawx_on_indoor_obs(&ctx->eng, &obs, now_ms, &out);
    if (ctx->eng.state != CLAWX_STATE_WARNING_1 || ctx->eng.event_id != 2) {
        fprintf(stderr, "proof2 setup failed: expected WARNING_1 event_id=2\n");
        ctx->failed = 1;
        ctx->done = 1;
        return;
    }

    if (arm_deadline_timer(ctx, ctx->eng.event_id, PROOF2_DEADLINE_MS) != 0) {
        ctx->failed = 1;
        ctx->done = 1;
        return;
    }

    /* Send ACK pulse for event 2, then stale pulse for event 1 and racing pulse for event 2, then QUIT. */
    (void)MsgSendPulse(ctx->coid, SIGEV_PULSE_PRIO_INHERIT, ctx->ack_code, (int)ctx->eng.event_id);
    (void)MsgSendPulse(ctx->coid, SIGEV_PULSE_PRIO_INHERIT, ctx->deadline_code, 1);
    (void)MsgSendPulse(ctx->coid, SIGEV_PULSE_PRIO_INHERIT, ctx->deadline_code, 2);
    (void)MsgSendPulse(ctx->coid, SIGEV_PULSE_PRIO_INHERIT, ctx->quit_code, 0);
}

static int on_deadline_pulse(message_context_t *ctp, int code, unsigned flags, void *handle) {
    probe_ctx_t *ctx = (probe_ctx_t *)handle;
    uint32_t pulse_event_id = (uint32_t)ctp->msg->pulse.value.sival_int;
    clawx_output_t out;
    size_t i;
    bool escalated = false;
    bool dropped = false;

    (void)code;
    (void)flags;

    if (!ctx->proof1_passed && pulse_event_id == 1 && ctx->eng.event_id == 1) {
        ctx->fire_ns = mono_now_ns();
        clawx_on_timer(&ctx->eng, CLAWX_TIMER_ACK_DEADLINE, pulse_event_id, mono_now_ms(), &out);
        for (i = 0; i < out.count; ++i) {
            if (out.items[i].kind == CLAWX_ACT_ESCALATE_UPSTREAM &&
                out.items[i].classification == CLAWX_CLASS_ROOM_INCIDENT &&
                out.items[i].room_fault) {
                escalated = true;
            }
        }
        if (escalated && ctx->eng.state == CLAWX_STATE_WARNING_1_ESCALATED) {
            ctx->proof1_passed = 1;
            log_event(ctx, 101, SLOG2_INFO, "proof1_deadline_escalated", pulse_event_id);
            start_proof2(ctx);
        } else {
            fprintf(stderr, "proof1 failed: expected ROOM_INCIDENT escalation\n");
            ctx->failed = 1;
            ctx->done = 1;
        }
        return 0;
    }

    clawx_on_timer(&ctx->eng, CLAWX_TIMER_ACK_DEADLINE, pulse_event_id, mono_now_ms(), &out);
    for (i = 0; i < out.count; ++i) {
        if (out.items[i].kind == CLAWX_ACT_ESCALATE_UPSTREAM) {
            ctx->proof2_false_escalations++;
        }
        if (out.items[i].kind == CLAWX_ACT_EVENT_DROPPED &&
            out.items[i].drop_reason == CLAWX_DROP_STALE_PULSE) {
            dropped = true;
        }
    }
    if (dropped) {
        ctx->proof2_stale_drops++;
        log_event(ctx, 103, SLOG2_INFO, "proof2_stale_pulse_dropped", pulse_event_id);
    }
    return 0;
}

static int on_ack_pulse(message_context_t *ctp, int code, unsigned flags, void *handle) {
    probe_ctx_t *ctx = (probe_ctx_t *)handle;
    uint32_t ev_id = (uint32_t)ctp->msg->pulse.value.sival_int;
    clawx_output_t out;

    (void)code;
    (void)flags;

    (void)disarm_deadline_timer(ctx);
    clawx_on_ack(&ctx->eng, ev_id, ctx->eng.revision, mono_now_ms(), &out);
    if (ctx->eng.acked && ctx->eng.event_id == ev_id) {
        ctx->proof2_acked = 1;
        log_event(ctx, 102, SLOG2_INFO, "proof2_acked_timer_cancelled", ev_id);
    }
    return 0;
}

static int on_quit_pulse(message_context_t *ctp, int code, unsigned flags, void *handle) {
    probe_ctx_t *ctx = (probe_ctx_t *)handle;
    (void)ctp;
    (void)code;
    (void)flags;
    ctx->done = 1;
    return 0;
}

int main(void) {
    probe_ctx_t ctx;
    resmgr_attr_t resmgr_attr;
    resmgr_connect_funcs_t connect_funcs;
    resmgr_io_funcs_t io_funcs;
    iofunc_attr_t dev_attr;
    dispatch_context_t *ctp = NULL;
    int chid = -1;
    int attach_id = -1;
    bool attached_global = false;
    struct utsname uts;
    struct timespec res_ts;
    slog2_buffer_set_config_t slog_cfg;
    clawx_config_t cfg;
    clawx_obs_t obs;
    clawx_output_t out;
    uint64_t now_ms;
    uint64_t actual_us;
    int64_t jitter_us;

    memset(&ctx, 0, sizeof(ctx));

    /* Register dedicated slog2 buffer (non-fatal if slogger2 unavailable). */
    memset(&slog_cfg, 0, sizeof(slog_cfg));
    slog_cfg.buffer_set_name = "clawx_probe";
    slog_cfg.num_buffers = 1;
    slog_cfg.verbosity_level = SLOG2_INFO;
    slog_cfg.buffer_config[0].buffer_name = "ipc_timer";
    slog_cfg.buffer_config[0].num_pages = 1;
    (void)slog2_register(&slog_cfg, &ctx.slog_buf, 0);

    chid = ChannelCreate(_NTO_CHF_UNBLOCK | _NTO_CHF_DISCONNECT);
    if (chid == -1) {
        perror("ChannelCreate");
        return 1;
    }
    ctx.dpp = dispatch_create_channel(chid, 0);
    if (!ctx.dpp) {
        perror("dispatch_create_channel");
        return 1;
    }

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    iofunc_attr_init(&dev_attr, S_IFNAM | 0660, NULL, NULL);
    memset(&resmgr_attr, 0, sizeof(resmgr_attr));
    resmgr_attr.nparts_max = 1;
    resmgr_attr.msg_max_size = 2048;

    attach_id = resmgr_attach(ctx.dpp, &resmgr_attr, PROBE_PATH, _FTYPE_ANY, 0, &connect_funcs, &io_funcs, &dev_attr);
    if (attach_id != -1) {
        attached_global = true;
    } else {
        /* Unprivileged users fall back to a process-local attachment cleanly. */
        resmgr_attr.flags |= RESMGR_FLAG_ATTACH_LOCAL;
        attach_id = resmgr_attach(ctx.dpp, &resmgr_attr, NULL, _FTYPE_ANY, 0, &connect_funcs, &io_funcs, &dev_attr);
        if (attach_id == -1) {
            perror("resmgr_attach");
            return 1;
        }
    }

    ctx.deadline_code = pulse_attach(ctx.dpp, MSG_FLAG_ALLOC_PULSE, 0, on_deadline_pulse, &ctx);
    ctx.ack_code = pulse_attach(ctx.dpp, MSG_FLAG_ALLOC_PULSE, 0, on_ack_pulse, &ctx);
    ctx.quit_code = pulse_attach(ctx.dpp, MSG_FLAG_ALLOC_PULSE, 0, on_quit_pulse, &ctx);
    if (ctx.deadline_code == -1 || ctx.ack_code == -1 || ctx.quit_code == -1) {
        perror("pulse_attach");
        return 1;
    }

    ctx.coid = message_connect(ctx.dpp, MSG_FLAG_SIDE_CHANNEL);
    if (ctx.coid == -1) {
        perror("message_connect");
        return 1;
    }

    /* Configure engine with 0ms sustain so Proof 1 & 2 test real QNX CLOCK_MONOTONIC timers directly. */
    cfg = clawx_default_config();
    cfg.warn1_sustain_ms = 0;
    cfg.recovery_sustain_ms = 0;
    cfg.ack_window_ms = PROBE_DEADLINE_MS;
    clawx_engine_init(&ctx.eng, &cfg);

    now_ms = mono_now_ms();
    memset(&obs, 0, sizeof(obs));
    snprintf(obs.boot_id, sizeof(obs.boot_id), "probe-outdoor");
    obs.seq = 1;
    obs.observed_ms = now_ms;
    obs.freshness_ttl_ms = 600000;
    obs.temp_mc = 11200;
    obs.quality = CLAWX_QUALITY_OK;
    clawx_on_outdoor_obs(&ctx.eng, &obs, now_ms, &out);

    memset(&obs, 0, sizeof(obs));
    snprintf(obs.boot_id, sizeof(obs.boot_id), "probe-indoor");
    obs.seq = 1;
    obs.observed_ms = now_ms;
    obs.freshness_ttl_ms = 30000;
    obs.temp_mc = 27800;
    obs.quality = CLAWX_QUALITY_OK;
    clawx_on_indoor_obs(&ctx.eng, &obs, now_ms, &out);

    if (ctx.eng.state != CLAWX_STATE_WARNING_1 || ctx.eng.event_id != 1) {
        fprintf(stderr, "proof1 setup failed: expected WARNING_1 event_id=1\n");
        return 1;
    }

    if (arm_deadline_timer(&ctx, ctx.eng.event_id, PROBE_DEADLINE_MS) != 0) {
        return 1;
    }

    ctp = dispatch_context_alloc(ctx.dpp);
    if (!ctp) {
        perror("dispatch_context_alloc");
        (void)disarm_deadline_timer(&ctx);
        if (ctx.timer_created) {
            timer_delete(ctx.deadline_tid);
        }
        ConnectDetach(ctx.coid);
        resmgr_detach(ctx.dpp, attach_id, 0);
        dispatch_destroy(ctx.dpp);
        return 1;
    }

    while (!ctx.done) {
        if (dispatch_block(ctp) == NULL) {
            if (errno == EINTR) {
                continue;
            }
            perror("dispatch_block");
            ctx.failed = 1;
            break;
        }
        (void)dispatch_handler(ctp);
    }

    (void)disarm_deadline_timer(&ctx);
    if (ctx.timer_created) {
        timer_delete(ctx.deadline_tid);
    }
    dispatch_context_free(ctp);
    ConnectDetach(ctx.coid);
    resmgr_detach(ctx.dpp, attach_id, 0);
    dispatch_destroy(ctx.dpp);

    memset(&uts, 0, sizeof(uts));
    (void)uname(&uts);
    memset(&res_ts, 0, sizeof(res_ts));
    (void)clock_getres(CLOCK_MONOTONIC, &res_ts);

    actual_us = (ctx.fire_ns >= ctx.arm_ns) ? ((ctx.fire_ns - ctx.arm_ns) / 1000ULL) : 0ULL;
    jitter_us = (int64_t)actual_us - (int64_t)(PROBE_DEADLINE_MS * 1000U);

    printf("os=%s %s %s %s\n", uts.sysname, uts.release, uts.version, uts.machine);
    printf("resmgr_attach=%s\n", attached_global ? PROBE_PATH : "local_private");
    printf("clock_monotonic_res_ns=%ld\n", (long)res_ts.tv_nsec);
    printf("proof1_target_us=%u\n", PROBE_DEADLINE_MS * 1000U);
    printf("proof1_actual_us=%" PRIu64 "\n", actual_us);
    printf("proof1_jitter_us=%" PRId64 "\n", jitter_us);
    printf("proof1_passed=%d\n", ctx.proof1_passed);
    printf("proof2_acked=%d\n", ctx.proof2_acked);
    printf("proof2_stale_drops=%d\n", ctx.proof2_stale_drops);
    printf("proof2_false_escalations=%d\n", ctx.proof2_false_escalations);
    printf("target_caveat=QEMU_VM_HOST_SCHEDULING_NOT_BARE_METAL_RT\n");

    if (ctx.failed || !ctx.proof1_passed || !ctx.proof2_acked ||
        ctx.proof2_stale_drops < 2 || ctx.proof2_false_escalations != 0) {
        fprintf(stderr, "FAIL: clawx_ipc_probe checks did not pass\n");
        return 1;
    }

    printf("OK: QNX 8.0 native resmgr pulse/timer IPC probe passed\n");
    return 0;
}
