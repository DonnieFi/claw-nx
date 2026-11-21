#if !defined(__QNX__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include <errno.h>
#include <inttypes.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#if defined(__QNX__)
#include <sched.h>
#include <sys/slog2.h>
#endif

#include "clawx_engine.h"
#include "sensor_ingress.h"

#define DEFAULT_BIND_IP    "0.0.0.0"
#define DEFAULT_PORT       41234U
#define DEFAULT_PEER_ID    "esp8266.office.1"
#define DEFAULT_ENTITY_ID  "room.office.dht11"
#define DEFAULT_KEY_ID     "esp8266-office"
#define DEFAULT_SECRET_ENV "CLAWX_ESP8266_SECRET"
#define DEFAULT_POLL_MS    250

#if defined(__QNX__)
#define INGRESS_QNX_PRIORITY 10
#define SLOG_CODE_OBS        100U
#define SLOG_CODE_REJECT     101U
#define SLOG_CODE_ACTION     102U
static slog2_buffer_t g_slog_buf = NULL;
#endif

static volatile sig_atomic_t g_stop = 0;

static void handle_signal(int sig) {
    (void)sig;
    g_stop = 1;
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

static uint64_t mono_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return ((uint64_t)ts.tv_sec * 1000ULL) + ((uint64_t)ts.tv_nsec / 1000000ULL);
}

static const char *state_name(clawx_state_t st) {
    switch (st) {
    case CLAWX_STATE_NORMAL:              return "normal";
    case CLAWX_STATE_UNAVAILABLE:         return "unavailable";
    case CLAWX_STATE_WARNING_1:           return "warning_1";
    case CLAWX_STATE_WARNING_1_ESCALATED: return "warning_1_escalated";
    case CLAWX_STATE_WARNING_2:           return "warning_2";
    default:                              return "unknown";
    }
}

static const char *status_name(clawx_ingress_status_t st) {
    switch (st) {
    case CLAWX_INGRESS_OK:         return "ok";
    case CLAWX_INGRESS_ERR_SIZE:   return "oversized";
    case CLAWX_INGRESS_ERR_PARSE:  return "parse_error";
    case CLAWX_INGRESS_ERR_AUTH:   return "auth_failed";
    case CLAWX_INGRESS_ERR_ENTITY: return "entity_mismatch";
    default:                       return "unknown";
    }
}

static void log_line(uint16_t code, const char *level, uint32_t event_id, const char *msg) {
#if defined(__QNX__)
    if (g_slog_buf != NULL) {
        uint8_t sev = (strcmp(level, "WARN") == 0) ? SLOG2_WARNING : SLOG2_INFO;
        (void)slog2f(g_slog_buf, code, sev, "event_id=%" PRIu32 " %s", event_id, msg);
    }
#else
    (void)code;
#endif
    fprintf(stderr, "[clawx-ingress][%s] event_id=%" PRIu32 " %s\n", level, event_id, msg);
}

static void log_actions(const clawx_output_t *out) {
    size_t i;
    char msg[160];

    for (i = 0; i < out->count; ++i) {
        const clawx_action_t *a = &out->items[i];
        if (a->kind == CLAWX_ACT_TIMER_ARM || a->kind == CLAWX_ACT_TIMER_CANCEL) {
            continue;
        }
        snprintf(
            msg,
            sizeof(msg),
            "action=%d state=%s rev=%" PRIu32 " drop=%d",
            (int)a->kind,
            state_name(a->state),
            a->revision,
            (int)a->drop_reason
        );
        log_line(
#if defined(__QNX__)
            SLOG_CODE_ACTION,
#else
            0,
#endif
            (a->kind == CLAWX_ACT_EVENT_DROPPED || a->kind == CLAWX_ACT_BUOY_UNAVAILABLE) ? "WARN" : "INFO",
            a->event_id,
            msg
        );
    }
}

static void usage(const char *prog) {
    fprintf(
        stderr,
        "Usage: %s [--bind IP] [--port PORT] [--peer PEER_ID] [--entity ENTITY_ID]\n"
        "          [--key-id KEY_ID] [--secret-env VAR] [--poll-ms MS] [--once]\n",
        prog
    );
}

int main(int argc, char **argv) {
    const char *bind_ip = DEFAULT_BIND_IP;
    uint16_t port = DEFAULT_PORT;
    const char *peer_id = DEFAULT_PEER_ID;
    const char *entity_id = DEFAULT_ENTITY_ID;
    const char *key_id = DEFAULT_KEY_ID;
    const char *secret_env = DEFAULT_SECRET_ENV;
    int poll_ms = DEFAULT_POLL_MS;
    bool run_once = false;
    const char *secret;
    clawx_peer_auth_t auth;
    clawx_engine_t eng;
    struct sigaction sa;
    uint16_t bound_port = 0;
    int sock_fd;
    int i;
    char pkt[CLAWX_MAX_MSG_BYTES + 2];
    char msg[192];

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--bind") == 0 && i + 1 < argc) {
            bind_ip = argv[++i];
        } else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            long p = 0;
            if (!parse_long_strict(argv[++i], 1, 65535, &p)) {
                fprintf(stderr, "invalid --port\n");
                return 2;
            }
            port = (uint16_t)p;
        } else if (strcmp(argv[i], "--peer") == 0 && i + 1 < argc) {
            peer_id = argv[++i];
        } else if (strcmp(argv[i], "--entity") == 0 && i + 1 < argc) {
            entity_id = argv[++i];
        } else if (strcmp(argv[i], "--key-id") == 0 && i + 1 < argc) {
            key_id = argv[++i];
        } else if (strcmp(argv[i], "--secret-env") == 0 && i + 1 < argc) {
            secret_env = argv[++i];
        } else if (strcmp(argv[i], "--poll-ms") == 0 && i + 1 < argc) {
            long pm = 0;
            if (!parse_long_strict(argv[++i], 10, 5000, &pm)) {
                fprintf(stderr, "invalid --poll-ms (expected 10..5000)\n");
                return 2;
            }
            poll_ms = (int)pm;
        } else if (strcmp(argv[i], "--once") == 0) {
            run_once = true;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(argv[0]);
            return 0;
        } else {
            usage(argv[0]);
            return 2;
        }
    }

    secret = getenv(secret_env);
    if (!secret || secret[0] == '\0') {
        fprintf(stderr, "missing HMAC secret in environment variable %s\n", secret_env);
        return 2;
    }

#if defined(__QNX__)
    {
        struct sched_param sp;
        slog2_buffer_set_config_t scfg;
        memset(&scfg, 0, sizeof(scfg));
        scfg.buffer_set_name = "clawx_ingress";
        scfg.num_buffers = 1;
        scfg.verbosity_level = SLOG2_INFO;
        scfg.buffer_config[0].buffer_name = "udp";
        scfg.buffer_config[0].num_pages = 1;
        (void)slog2_register(&scfg, &g_slog_buf, 0);

        memset(&sp, 0, sizeof(sp));
        sp.sched_priority = INGRESS_QNX_PRIORITY;
        if (sched_setparam(0, &sp) != 0) {
            snprintf(msg, sizeof(msg), "sched_setparam(prio=%d) failed: %s", INGRESS_QNX_PRIORITY, strerror(errno));
            log_line(SLOG_CODE_OBS, "WARN", 0, msg);
        }
    }
#endif

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    (void)sigaction(SIGINT, &sa, NULL);
    (void)sigaction(SIGTERM, &sa, NULL);

    auth.peer_id = peer_id;
    auth.entity_id = entity_id;
    auth.key_id = key_id;
    auth.secret = secret;

    clawx_engine_init(&eng, NULL);

    sock_fd = clawx_udp_bind(bind_ip, port, &bound_port);
    if (sock_fd < 0) {
        fprintf(stderr, "failed to bind UDP %s:%u: %s\n", bind_ip, (unsigned)port, strerror(errno));
        return 1;
    }

    snprintf(
        msg,
        sizeof(msg),
        "listening udp=%s:%u peer=%s entity=%s key_id=%s",
        bind_ip,
        (unsigned)bound_port,
        peer_id,
        entity_id,
        key_id
    );
    log_line(
#if defined(__QNX__)
        SLOG_CODE_OBS,
#else
        0,
#endif
        "INFO",
        0,
        msg
    );

    while (!g_stop) {
        struct pollfd pfd;
        clawx_output_t out;
        uint64_t now_ms;
        int rc;

        pfd.fd = sock_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;

        rc = poll(&pfd, 1, poll_ms);
        now_ms = mono_now_ms();

        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            fprintf(stderr, "poll failed: %s\n", strerror(errno));
            close(sock_fd);
            return 1;
        }

        if (rc == 0) {
            clawx_ingress_check_stale(&eng, now_ms, &out);
            log_actions(&out);
            if (run_once) {
                break;
            }
            continue;
        }

        {
            ssize_t n = recvfrom(sock_fd, pkt, sizeof(pkt), 0, NULL, NULL);
            clawx_parsed_obs_t parsed;
            clawx_ingress_status_t st;

            if (n <= 0) {
                clawx_ingress_check_stale(&eng, now_ms, &out);
                log_actions(&out);
                if (n < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK && errno != ECONNREFUSED) {
                    fprintf(stderr, "recvfrom failed: %s\n", strerror(errno));
                    close(sock_fd);
                    return 1;
                }
                continue;
            }
            if ((size_t)n > CLAWX_MAX_MSG_BYTES) {
                log_line(
#if defined(__QNX__)
                    SLOG_CODE_REJECT,
#else
                    0,
#endif
                    "WARN",
                    eng.event_id,
                    "dropped oversized packet (>2048 bytes)"
                );
                clawx_ingress_check_stale(&eng, now_ms, &out);
                log_actions(&out);
                if (run_once) {
                    break;
                }
                continue;
            }

            st = clawx_parse_and_verify_obs(pkt, (size_t)n, &auth, &parsed);
            if (st != CLAWX_INGRESS_OK) {
                snprintf(msg, sizeof(msg), "rejected packet reason=%s bytes=%zd", status_name(st), n);
                log_line(
#if defined(__QNX__)
                    SLOG_CODE_REJECT,
#else
                    0,
#endif
                    "WARN",
                    eng.event_id,
                    msg
                );
                clawx_ingress_check_stale(&eng, now_ms, &out);
                log_actions(&out);
                if (run_once) {
                    break;
                }
                continue;
            }

            clawx_ingress_apply_obs(&eng, &parsed, now_ms, &out);
            snprintf(
                msg,
                sizeof(msg),
                "obs boot=%s seq=%" PRIu32 " temp_mc=%" PRId32 " hum_mpct=%" PRId32 " state=%s",
                parsed.obs.boot_id,
                parsed.obs.seq,
                parsed.obs.temp_mc,
                parsed.humidity_mpct,
                state_name(eng.state)
            );
            log_line(
#if defined(__QNX__)
                SLOG_CODE_OBS,
#else
                0,
#endif
                "INFO",
                eng.event_id,
                msg
            );
            log_actions(&out);
        }

        if (run_once) {
            break;
        }
    }

    close(sock_fd);
    return 0;
}
