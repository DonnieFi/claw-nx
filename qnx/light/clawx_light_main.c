#if !defined(__QNX__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(__QNX__)
#include <sched.h>
#include <sys/slog2.h>
#endif

#include "clawx_engine.h"
#include "light_adapter.h"

#define DEFAULT_PEER_ID    "light.office.1"
#define DEFAULT_KEY_ID     "light-office"
#define DEFAULT_TOKEN_ENV  "CLAWX_LIGHT_TOKEN"
#define DEFAULT_SECRET_ENV "CLAWX_LIGHT_HMAC_SECRET"

#if defined(__QNX__)
#define LIGHT_QNX_PRIORITY 10
#define SLOG_CODE_LIGHT    300U
static slog2_buffer_t g_slog_buf = NULL;
#endif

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

static uint64_t mono_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return ((uint64_t)ts.tv_sec * 1000ULL) + ((uint64_t)ts.tv_nsec / 1000000ULL);
}

static void utc_now_iso(char *buf, size_t cap) {
    time_t now = time(NULL);
    struct tm tm_utc;
    if (gmtime_r(&now, &tm_utc) != NULL && strftime(buf, cap, "%Y-%m-%dT%H:%M:%SZ", &tm_utc) > 0) {
        return;
    }
    snprintf(buf, cap, "1970-01-01T00:00:00Z");
}

static void usage(const char *prog) {
    fprintf(
        stderr,
        "Usage: %s --backend hue|ha_local --host IP --port PORT --target ID_OR_ENTITY\n"
        "          --action alert_room|alert_weather|urgent|clear\n"
        "          [--token-env VAR] [--key-id KEY] [--secret-env VAR]\n"
        "          [--event-id N] [--revision N] [--timeout-ms MS] [--retries N]\n",
        prog
    );
}

int main(int argc, char **argv) {
    clawx_light_config_t cfg;
    clawx_light_state_t st;
    clawx_light_result_t res;
    clawx_action_t act;
    const char *backend_str = NULL;
    const char *action_str = NULL;
    const char *token_env = DEFAULT_TOKEN_ENV;
    const char *secret_env = DEFAULT_SECRET_ENV;
    char utc[32];
    char cmd_id[64];
    char receipt[CLAWX_LIGHT_MAX_MSG_BYTES + 1];
    int i;

    memset(&cfg, 0, sizeof(cfg));
    memset(&res, 0, sizeof(res));
    memset(&act, 0, sizeof(act));
    receipt[0] = '\0';
    cfg.peer_id = DEFAULT_PEER_ID;
    cfg.key_id = DEFAULT_KEY_ID;
    cfg.timeout_ms = 1500;
    cfg.max_retries = 2;
    cfg.backoff_ms = 100;
    act.kind = CLAWX_ACT_LOCAL_ACTUATOR;
    act.event_id = 1;
    act.revision = 1;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--backend") == 0 && i + 1 < argc) {
            backend_str = argv[++i];
        } else if (strcmp(argv[i], "--host") == 0 && i + 1 < argc) {
            cfg.host_ip = argv[++i];
        } else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            long p = 0;
            if (!parse_long_strict(argv[++i], 1, 65535, &p)) {
                fprintf(stderr, "invalid --port\n");
                return 2;
            }
            cfg.port = (uint16_t)p;
        } else if (strcmp(argv[i], "--target") == 0 && i + 1 < argc) {
            cfg.target_id = argv[++i];
        } else if (strcmp(argv[i], "--action") == 0 && i + 1 < argc) {
            action_str = argv[++i];
        } else if (strcmp(argv[i], "--token-env") == 0 && i + 1 < argc) {
            token_env = argv[++i];
        } else if (strcmp(argv[i], "--key-id") == 0 && i + 1 < argc) {
            cfg.key_id = argv[++i];
        } else if (strcmp(argv[i], "--secret-env") == 0 && i + 1 < argc) {
            secret_env = argv[++i];
        } else if (strcmp(argv[i], "--event-id") == 0 && i + 1 < argc) {
            long v = 0;
            if (!parse_long_strict(argv[++i], 0, 2147483647L, &v)) {
                fprintf(stderr, "invalid --event-id\n");
                return 2;
            }
            act.event_id = (uint32_t)v;
        } else if (strcmp(argv[i], "--revision") == 0 && i + 1 < argc) {
            long v = 0;
            if (!parse_long_strict(argv[++i], 1, 2147483647L, &v)) {
                fprintf(stderr, "invalid --revision\n");
                return 2;
            }
            act.revision = (uint32_t)v;
        } else if (strcmp(argv[i], "--timeout-ms") == 0 && i + 1 < argc) {
            long v = 0;
            if (!parse_long_strict(argv[++i], 100, 5000, &v)) {
                fprintf(stderr, "invalid --timeout-ms\n");
                return 2;
            }
            cfg.timeout_ms = (uint32_t)v;
        } else if (strcmp(argv[i], "--retries") == 0 && i + 1 < argc) {
            long v = 0;
            if (!parse_long_strict(argv[++i], 0, 3, &v)) {
                fprintf(stderr, "invalid --retries\n");
                return 2;
            }
            cfg.max_retries = (uint32_t)v;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(argv[0]);
            return 0;
        } else {
            usage(argv[0]);
            return 2;
        }
    }

    if (!backend_str || !cfg.host_ip || cfg.port == 0 || !cfg.target_id || !action_str) {
        usage(argv[0]);
        return 2;
    }
    if (strcmp(backend_str, "hue") == 0) {
        cfg.backend = CLAWX_LIGHT_BACKEND_HUE;
    } else if (strcmp(backend_str, "ha_local") == 0) {
        cfg.backend = CLAWX_LIGHT_BACKEND_HA_LOCAL;
    } else {
        fprintf(stderr, "unknown --backend (expected hue or ha_local)\n");
        return 2;
    }

    if (strcmp(action_str, "alert_room") == 0) {
        act.state = CLAWX_STATE_WARNING_1_ESCALATED;
        act.classification = CLAWX_CLASS_ROOM_INCIDENT;
        act.room_fault = true;
    } else if (strcmp(action_str, "alert_weather") == 0) {
        act.state = CLAWX_STATE_WARNING_1_ESCALATED;
        act.classification = CLAWX_CLASS_WEATHER;
    } else if (strcmp(action_str, "urgent") == 0) {
        act.state = CLAWX_STATE_WARNING_2;
        act.classification = CLAWX_CLASS_ROOM_INCIDENT;
        act.room_fault = true;
        act.urgent = true;
    } else if (strcmp(action_str, "clear") == 0) {
        act.state = CLAWX_STATE_NORMAL;
        act.classification = CLAWX_CLASS_NONE;
    } else {
        fprintf(stderr, "unknown --action\n");
        return 2;
    }

    cfg.auth_token = getenv(token_env);
    cfg.hmac_secret = getenv(secret_env);
    if (!cfg.auth_token || cfg.auth_token[0] == '\0') {
        fprintf(stderr, "missing light API token in env %s\n", token_env);
        return 2;
    }

#if defined(__QNX__)
    {
        struct sched_param sp;
        slog2_buffer_set_config_t scfg;
        memset(&scfg, 0, sizeof(scfg));
        scfg.buffer_set_name = "clawx_light";
        scfg.num_buffers = 1;
        scfg.verbosity_level = SLOG2_INFO;
        scfg.buffer_config[0].buffer_name = "lan";
        scfg.buffer_config[0].num_pages = 1;
        (void)slog2_register(&scfg, &g_slog_buf, 0);

        memset(&sp, 0, sizeof(sp));
        sp.sched_priority = LIGHT_QNX_PRIORITY;
        if (sched_setparam(0, &sp) != 0) {
            fprintf(stderr, "[clawx-light][WARN] sched_setparam failed: %s\n", strerror(errno));
        }
    }
#endif

    {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = SIG_IGN;
        (void)sigaction(SIGPIPE, &sa, NULL);
    }

    clawx_light_state_init(&st);
    utc_now_iso(utc, sizeof(utc));
    {
        uint64_t now_ms = mono_now_ms();
        snprintf(cmd_id, sizeof(cmd_id), "cmd-light-ev%" PRIu32 "-rev%" PRIu32 "-%" PRIu64,
                 act.event_id, act.revision, now_ms);

        (void)clawx_light_apply_action(
            &cfg,
            &st,
            &act,
            cmd_id,
            now_ms,
            utc,
            &res,
            receipt,
            sizeof(receipt)
        );
    }

#if defined(__QNX__)
    if (g_slog_buf != NULL) {
        (void)slog2f(
            g_slog_buf,
            SLOG_CODE_LIGHT,
            (res.status == CLAWX_LIGHT_OK) ? SLOG2_INFO : SLOG2_WARNING,
            "event_id=%" PRIu32 " stage=%s reason=%s attempts=%" PRIu32 " http=%d",
            act.event_id,
            res.stage,
            res.reason,
            res.attempts,
            res.http_status
        );
    }
#endif

    fprintf(
        stderr,
        "[clawx-light][%s] event_id=%" PRIu32 " stage=%s reason=%s attempts=%" PRIu32 " http=%d\n",
        (res.status == CLAWX_LIGHT_OK) ? "INFO" : "WARN",
        act.event_id,
        res.stage,
        res.reason,
        res.attempts,
        res.http_status
    );
    if (receipt[0] != '\0') {
        printf("%s\n", receipt);
    }
    return (res.status == CLAWX_LIGHT_OK) ? 0 : 1;
}
