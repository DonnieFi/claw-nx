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
#include <time.h>
#include <unistd.h>

#if defined(__QNX__)
#include <sched.h>
#include <sys/slog2.h>
#endif

#include "buoy_bridge.h"
#include "clawx_engine.h"
#include "sensor_ingress.h"

#define DEFAULT_BIND_IP       "0.0.0.0"
#define DEFAULT_PORT          41235U
#define DEFAULT_QNX_PEER_ID   "qnx.orchestrator"
#define DEFAULT_QNX_KEY_ID    "qnx-orchestrator"
#define DEFAULT_QNX_SEC_ENV   "CLAWX_QNX_SECRET"
#define DEFAULT_POLL_MS       250

#if defined(__QNX__)
/* Network I/O worker stays at default priority 10 (strictly below rule/timer threads in pxl.13). */
#define BUOY_QNX_PRIORITY 10
#define SLOG_CODE_BUOY    200U
static slog2_buffer_t g_slog_buf = NULL;
#endif

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig) {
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

static void utc_now_iso(char *buf, size_t cap) {
    time_t now = time(NULL);
    struct tm tm_utc;
    if (gmtime_r(&now, &tm_utc) != NULL && strftime(buf, cap, "%Y-%m-%dT%H:%M:%SZ", &tm_utc) > 0) {
        return;
    }
    snprintf(buf, cap, "1970-01-01T00:00:00Z");
}

static void log_buoy(const char *level, uint32_t event_id, const char *msg) {
#if defined(__QNX__)
    if (g_slog_buf != NULL) {
        uint8_t sev = (strcmp(level, "WARN") == 0) ? SLOG2_WARNING : SLOG2_INFO;
        (void)slog2f(g_slog_buf, SLOG_CODE_BUOY, sev, "event_id=%" PRIu32 " %s", event_id, msg);
    }
#endif
    fprintf(stderr, "[clawx-buoy][%s] event_id=%" PRIu32 " %s\n", level, event_id, msg);
}

typedef struct {
    char peer_id[64];
    char entity_id[64];
    char key_id[64];
    char ip[64];
    uint16_t port;
    char secret_env[64];
} buoy_spec_t;

static bool parse_buoy_spec(const char *spec, buoy_spec_t *out) {
    char copy[256];
    char *parts[6];
    char *p;
    int count = 0;
    long port = 0;

    if (!spec || strlen(spec) >= sizeof(copy)) {
        return false;
    }
    strcpy(copy, spec);
    p = copy;
    while (count < 6) {
        parts[count++] = p;
        p = strchr(p, ',');
        if (!p) {
            break;
        }
        *p++ = '\0';
    }
    if (count != 6 || p != NULL) {
        return false;
    }
    if (!parse_long_strict(parts[4], 1, 65535, &port)) {
        return false;
    }
    snprintf(out->peer_id, sizeof(out->peer_id), "%s", parts[0]);
    snprintf(out->entity_id, sizeof(out->entity_id), "%s", parts[1]);
    snprintf(out->key_id, sizeof(out->key_id), "%s", parts[2]);
    snprintf(out->ip, sizeof(out->ip), "%s", parts[3]);
    out->port = (uint16_t)port;
    snprintf(out->secret_env, sizeof(out->secret_env), "%s", parts[5]);
    return out->peer_id[0] && out->entity_id[0] && out->key_id[0] && out->ip[0] && out->secret_env[0];
}

static void usage(const char *prog) {
    fprintf(
        stderr,
        "Usage: %s [--bind IP] [--port PORT] [--qnx-key-id KEY] [--qnx-secret-env ENV]\n"
        "          --buoy peer,entity,key_id,ip,port,secret_env [--buoy ...] [--poll-ms MS] [--once]\n",
        prog
    );
}

int main(int argc, char **argv) {
    const char *bind_ip = DEFAULT_BIND_IP;
    uint16_t port = DEFAULT_PORT;
    const char *qnx_key_id = DEFAULT_QNX_KEY_ID;
    const char *qnx_sec_env = DEFAULT_QNX_SEC_ENV;
    int poll_ms = DEFAULT_POLL_MS;
    bool run_once = false;
    buoy_spec_t specs[CLAWX_MAX_BUOYS];
    size_t spec_count = 0;
    const char *qnx_secret;
    clawx_qnx_signer_t signer;
    clawx_buoy_hub_t hub;
    clawx_engine_t eng;
    struct sigaction sa;
    uint16_t bound_port = 0;
    int sock_fd;
    int i;
    size_t s;
    char msg[256];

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
        } else if (strcmp(argv[i], "--qnx-key-id") == 0 && i + 1 < argc) {
            qnx_key_id = argv[++i];
        } else if (strcmp(argv[i], "--qnx-secret-env") == 0 && i + 1 < argc) {
            qnx_sec_env = argv[++i];
        } else if (strcmp(argv[i], "--buoy") == 0 && i + 1 < argc) {
            if (spec_count >= CLAWX_MAX_BUOYS || !parse_buoy_spec(argv[++i], &specs[spec_count])) {
                fprintf(stderr, "invalid --buoy spec\n");
                return 2;
            }
            spec_count++;
        } else if (strcmp(argv[i], "--poll-ms") == 0 && i + 1 < argc) {
            long pm = 0;
            if (!parse_long_strict(argv[++i], 10, 5000, &pm)) {
                fprintf(stderr, "invalid --poll-ms\n");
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

    if (spec_count == 0) {
        usage(argv[0]);
        return 2;
    }
    qnx_secret = getenv(qnx_sec_env);
    if (!qnx_secret || qnx_secret[0] == '\0') {
        fprintf(stderr, "missing QNX signing secret in env %s\n", qnx_sec_env);
        return 2;
    }

    signer.peer_id = DEFAULT_QNX_PEER_ID;
    signer.key_id = qnx_key_id;
    signer.secret = qnx_secret;
    clawx_buoy_hub_init(&hub, &signer);

    for (s = 0; s < spec_count; ++s) {
        const char *bsec = getenv(specs[s].secret_env);
        if (!bsec || bsec[0] == '\0') {
            fprintf(stderr, "missing Buoy secret in env %s\n", specs[s].secret_env);
            return 2;
        }
        if (!clawx_buoy_hub_add(
                &hub,
                specs[s].peer_id,
                specs[s].entity_id,
                specs[s].key_id,
                bsec,
                specs[s].ip,
                specs[s].port)) {
            fprintf(stderr, "failed to register buoy %s\n", specs[s].peer_id);
            return 2;
        }
    }

#if defined(__QNX__)
    {
        struct sched_param sp;
        slog2_buffer_set_config_t scfg;
        memset(&scfg, 0, sizeof(scfg));
        scfg.buffer_set_name = "clawx_buoy";
        scfg.num_buffers = 1;
        scfg.verbosity_level = SLOG2_INFO;
        scfg.buffer_config[0].buffer_name = "lan";
        scfg.buffer_config[0].num_pages = 1;
        (void)slog2_register(&scfg, &g_slog_buf, 0);

        memset(&sp, 0, sizeof(sp));
        sp.sched_priority = BUOY_QNX_PRIORITY;
        if (sched_setparam(0, &sp) != 0) {
            snprintf(msg, sizeof(msg), "sched_setparam(prio=%d) failed: %s", BUOY_QNX_PRIORITY, strerror(errno));
            log_buoy("WARN", 0, msg);
        }
    }
#endif

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    (void)sigaction(SIGINT, &sa, NULL);
    (void)sigaction(SIGTERM, &sa, NULL);

    clawx_engine_init(&eng, NULL);
    sock_fd = clawx_udp_bind(bind_ip, port, &bound_port);
    if (sock_fd < 0) {
        fprintf(stderr, "failed to bind UDP %s:%u: %s\n", bind_ip, (unsigned)port, strerror(errno));
        return 1;
    }

    snprintf(msg, sizeof(msg), "listening udp=%s:%u buoys=%zu", bind_ip, (unsigned)bound_port, hub.buoy_count);
    log_buoy("INFO", 0, msg);

    while (!g_stop) {
        struct pollfd pfd;
        clawx_output_t out;
        clawx_buoy_inbound_t inbound;
        clawx_buoy_status_t st;
        char utc[32];
        int ready;
        int rc;

        pfd.fd = sock_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        ready = poll(&pfd, 1, poll_ms);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            fprintf(stderr, "poll error: %s\n", strerror(errno));
            close(sock_fd);
            return 1;
        }
        if (ready == 0) {
            if (run_once) {
                break;
            }
            continue;
        }

        /* Sample clocks AFTER poll() wakes so sync_ack replies carry fresh timestamps. */
        utc_now_iso(utc, sizeof(utc));
        rc = clawx_buoy_poll_step(sock_fd, 0, &hub, &eng, mono_now_ms(), utc, &out, &inbound, &st);
        if (rc < 0) {
            fprintf(stderr, "buoy recv error: %s\n", strerror(errno));
            close(sock_fd);
            return 1;
        }
        if (rc == 1) {
            if (st != CLAWX_BUOY_OK) {
                snprintf(msg, sizeof(msg), "rejected buoy packet status=%d", (int)st);
                log_buoy("WARN", eng.event_id, msg);
            } else if (inbound.kind == CLAWX_BUOY_MSG_ACK) {
                snprintf(
                    msg,
                    sizeof(msg),
                    "ack from=%s rev=%" PRIu32 " seq=%" PRIu32 " actions=%zu",
                    hub.buoys[inbound.buoy_index].peer_id,
                    inbound.revision,
                    inbound.seq,
                    out.count
                );
                log_buoy("INFO", inbound.event_id, msg);
            } else if (inbound.kind == CLAWX_BUOY_MSG_RECEIPT) {
                snprintf(
                    msg,
                    sizeof(msg),
                    "receipt from=%s cmd=%s stage=%s reason=%s",
                    hub.buoys[inbound.buoy_index].peer_id,
                    inbound.id,
                    inbound.stage,
                    inbound.reason
                );
                log_buoy("INFO", inbound.event_id, msg);
            }
        }
        if (run_once) {
            break;
        }
    }

    close(sock_fd);
    return 0;
}
