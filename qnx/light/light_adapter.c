#if !defined(__QNX__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "light_adapter.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "hmac_sha256.h"

static uint64_t mono_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return ((uint64_t)ts.tv_sec * 1000ULL) + ((uint64_t)ts.tv_nsec / 1000000ULL);
}

static void sleep_bounded_ms(uint32_t ms) {
    struct timespec req;
    if (ms == 0) {
        return;
    }
    req.tv_sec = (time_t)(ms / 1000U);
    req.tv_nsec = (long)((ms % 1000U) * 1000000UL);
    (void)nanosleep(&req, NULL);
}

static bool is_safe_token(const char *s) {
    if (!s || s[0] == '\0') {
        return false;
    }
    while (*s != '\0') {
        unsigned char c = (unsigned char)*s++;
        if (c <= 0x20 || c >= 0x7f || c == '"' || c == '\\') {
            return false;
        }
    }
    return true;
}

static bool is_safe_path_token(const char *s) {
    if (!is_safe_token(s)) {
        return false;
    }
    while (*s != '\0') {
        char c = *s++;
        if (c == '/' || c == '?' || c == '#' || c == '%') {
            return false;
        }
    }
    return true;
}

static int remaining_budget_ms(uint64_t deadline_ms) {
    uint64_t now = mono_now_ms();
    if (now >= deadline_ms) {
        return 0;
    }
    uint64_t diff = deadline_ms - now;
    return (diff > 60000ULL) ? 60000 : (int)diff;
}

static bool parse_content_length(const char *headers, size_t hdr_len, size_t *out_len) {
    size_t i = 0;
    const char *key = "content-length:";
    const size_t key_len = 15;

    while (i < hdr_len) {
        size_t line_start = i;
        size_t line_end = i;
        while (line_end < hdr_len && headers[line_end] != '\r' && headers[line_end] != '\n') {
            line_end++;
        }
        if (line_end - line_start > key_len) {
            bool match = true;
            size_t k;
            for (k = 0; k < key_len; ++k) {
                char c = headers[line_start + k];
                if (c >= 'A' && c <= 'Z') {
                    c = (char)(c - 'A' + 'a');
                }
                if (c != key[k]) {
                    match = false;
                    break;
                }
            }
            if (match) {
                size_t p = line_start + key_len;
                unsigned long long val = 0;
                bool has_digit = false;
                while (p < line_end && (headers[p] == ' ' || headers[p] == '\t')) {
                    p++;
                }
                while (p < line_end && headers[p] >= '0' && headers[p] <= '9') {
                    has_digit = true;
                    if (val > 1048576ULL) {
                        return false;
                    }
                    val = val * 10ULL + (unsigned long long)(headers[p] - '0');
                    p++;
                }
                while (p < line_end && (headers[p] == ' ' || headers[p] == '\t')) {
                    p++;
                }
                if (has_digit && p == line_end) {
                    *out_len = (size_t)val;
                    return true;
                }
                return false;
            }
        }
        i = line_end;
        while (i < hdr_len && (headers[i] == '\r' || headers[i] == '\n')) {
            i++;
        }
    }
    return false;
}

static bool hue_body_has_error(const char *resp) {
    const char *body = strstr(resp, "\r\n\r\n");
    const char *p = body ? (body + 4) : resp;
    while ((p = strstr(p, "\"error\"")) != NULL) {
        p += 7;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            p++;
        }
        if (*p == ':') {
            return true;
        }
    }
    return false;
}

/* Executes one non-blocking bounded HTTP/1.1 request over IPv4 TCP with total deadline_ms. */
static clawx_light_status_t http_request_bounded(
    const char *host_ip,
    uint16_t port,
    const char *request,
    size_t req_len,
    uint32_t timeout_ms,
    int *http_status_out,
    char *resp_buf,
    size_t resp_cap
) {
    struct sockaddr_in addr;
    struct pollfd pfd;
    uint64_t deadline_ms = mono_now_ms() + (uint64_t)timeout_ms;
    int fd;
    int flags;
    int rc;
    int so_err = 0;
    socklen_t so_len = sizeof(so_err);
    size_t sent = 0;
    size_t recvd = 0;
    bool headers_done = false;
    bool has_content_len = false;
    size_t content_len = 0;
    size_t body_offset = 0;

    if (http_status_out) {
        *http_status_out = 0;
    }
    if (resp_buf && resp_cap > 0) {
        resp_buf[0] = '\0';
    }

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, host_ip, &addr.sin_addr) != 1) {
        return CLAWX_LIGHT_ERR_CONFIG;
    }

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return CLAWX_LIGHT_ERR_CONNECT;
    }

    flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
        close(fd);
        return CLAWX_LIGHT_ERR_CONNECT;
    }

    rc = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
    if (rc < 0 && errno != EINPROGRESS) {
        close(fd);
        return CLAWX_LIGHT_ERR_CONNECT;
    }

    if (rc < 0) {
        for (;;) {
            int wait_ms = remaining_budget_ms(deadline_ms);
            if (wait_ms <= 0) {
                close(fd);
                return CLAWX_LIGHT_ERR_TIMEOUT;
            }
            pfd.fd = fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            rc = poll(&pfd, 1, wait_ms);
            if (rc == 0) {
                close(fd);
                return CLAWX_LIGHT_ERR_TIMEOUT;
            }
            if (rc < 0) {
                if (errno == EINTR) {
                    continue;
                }
                close(fd);
                return CLAWX_LIGHT_ERR_CONNECT;
            }
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &so_len) != 0 || so_err != 0) {
                close(fd);
                return CLAWX_LIGHT_ERR_CONNECT;
            }
            break;
        }
    }

    while (sent < req_len) {
        int wait_ms = remaining_budget_ms(deadline_ms);
        ssize_t n;
        if (wait_ms <= 0) {
            close(fd);
            return CLAWX_LIGHT_ERR_TIMEOUT;
        }
        pfd.fd = fd;
        pfd.events = POLLOUT;
        pfd.revents = 0;
        rc = poll(&pfd, 1, wait_ms);
        if (rc == 0) {
            close(fd);
            return CLAWX_LIGHT_ERR_TIMEOUT;
        }
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            close(fd);
            return CLAWX_LIGHT_ERR_CONNECT;
        }
#if defined(MSG_NOSIGNAL)
        n = send(fd, request + sent, req_len - sent, MSG_NOSIGNAL);
#else
        n = send(fd, request + sent, req_len - sent, 0);
#endif
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            close(fd);
            return CLAWX_LIGHT_ERR_CONNECT;
        }
        if (n == 0) {
            close(fd);
            return CLAWX_LIGHT_ERR_CONNECT;
        }
        sent += (size_t)n;
    }

    while (recvd + 1 < resp_cap) {
        int wait_ms = remaining_budget_ms(deadline_ms);
        ssize_t n;
        if (wait_ms <= 0) {
            close(fd);
            return CLAWX_LIGHT_ERR_TIMEOUT;
        }
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        rc = poll(&pfd, 1, wait_ms);
        if (rc == 0) {
            if (headers_done && has_content_len && (recvd - body_offset) >= content_len) {
                break;
            }
            close(fd);
            return CLAWX_LIGHT_ERR_TIMEOUT;
        }
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            close(fd);
            return CLAWX_LIGHT_ERR_CONNECT;
        }
        n = recv(fd, resp_buf + recvd, resp_cap - 1 - recvd, 0);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            close(fd);
            return CLAWX_LIGHT_ERR_CONNECT;
        }
        if (n == 0) {
            if (headers_done && has_content_len && (recvd - body_offset) < content_len) {
                close(fd);
                return CLAWX_LIGHT_ERR_HTTP;
            }
            break;
        }
        recvd += (size_t)n;
        resp_buf[recvd] = '\0';

        if (!headers_done) {
            char *hdr_end = strstr(resp_buf, "\r\n\r\n");
            if (hdr_end != NULL) {
                size_t hdr_len = (size_t)(hdr_end - resp_buf);
                headers_done = true;
                body_offset = hdr_len + 4;
                has_content_len = parse_content_length(resp_buf, hdr_len, &content_len);
            }
        }
        if (headers_done && has_content_len && (recvd - body_offset) >= content_len) {
            break;
        }
        if (headers_done && !has_content_len && strstr(resp_buf + body_offset, "0\r\n\r\n") != NULL) {
            break;
        }
    }

    close(fd);
    if (recvd == 0 || !headers_done) {
        return CLAWX_LIGHT_ERR_HTTP;
    }

    {
        int code = 0;
        if (sscanf(resp_buf, "HTTP/%*d.%*d %d", &code) != 1) {
            return CLAWX_LIGHT_ERR_HTTP;
        }
        if (http_status_out) {
            *http_status_out = code;
        }
        if (code < 200 || code >= 300) {
            return CLAWX_LIGHT_ERR_HTTP;
        }
    }
    return CLAWX_LIGHT_OK;
}

static int format_signed_receipt(
    char *buf,
    size_t buf_cap,
    const clawx_light_config_t *cfg,
    const char *receipt_id,
    const char *command_id,
    uint32_t event_id,
    uint32_t revision,
    const char *stage,
    uint64_t applied_mono_ms,
    const char *utc_iso,
    const char *reason
) {
    char unsigned_msg[CLAWX_LIGHT_MAX_MSG_BYTES + 1];
    char mac_hex[CLAWX_SHA256_HEX_LEN + 1];
    int n_uns;
    int n_out;

    if (!buf || buf_cap == 0 || !cfg || !is_safe_token(cfg->peer_id) || !is_safe_token(cfg->key_id) ||
        !cfg->hmac_secret || cfg->hmac_secret[0] == '\0' || !is_safe_token(receipt_id) || !is_safe_token(command_id) ||
        !is_safe_token(stage) || !is_safe_token(utc_iso) || !is_safe_token(reason)) {
        return -1;
    }

    n_uns = snprintf(
        unsigned_msg,
        sizeof(unsigned_msg),
        "{\"applied_mono_ms\":%" PRIu64 ",\"auth\":{\"key_id\":\"%s\",\"scheme\":\"hmac-sha256\"},"
        "\"command_id\":\"%s\",\"device_id\":\"%s\",\"event_id\":%" PRIu32 ","
        "\"kind\":\"command_receipt\",\"peer_id\":\"%s\",\"reason\":\"%s\","
        "\"receipt_id\":\"%s\",\"revision\":%" PRIu32 ",\"schema_version\":\"1.0.0\","
        "\"sent_mono_ms\":%" PRIu64 ",\"sent_utc\":\"%s\",\"stage\":\"%s\"}",
        applied_mono_ms,
        cfg->key_id,
        command_id,
        cfg->peer_id,
        event_id,
        cfg->peer_id,
        reason,
        receipt_id,
        revision,
        applied_mono_ms,
        utc_iso,
        stage
    );
    if (n_uns <= 0 || (size_t)n_uns >= sizeof(unsigned_msg)) {
        return -1;
    }

    clawx_hmac_sha256_hex(
        (const uint8_t *)cfg->hmac_secret,
        strlen(cfg->hmac_secret),
        (const uint8_t *)unsigned_msg,
        (size_t)n_uns,
        mac_hex
    );

    n_out = snprintf(
        buf,
        buf_cap,
        "{\"applied_mono_ms\":%" PRIu64 ",\"auth\":{\"key_id\":\"%s\",\"mac\":\"%s\",\"scheme\":\"hmac-sha256\"},"
        "\"command_id\":\"%s\",\"device_id\":\"%s\",\"event_id\":%" PRIu32 ","
        "\"kind\":\"command_receipt\",\"peer_id\":\"%s\",\"reason\":\"%s\","
        "\"receipt_id\":\"%s\",\"revision\":%" PRIu32 ",\"schema_version\":\"1.0.0\","
        "\"sent_mono_ms\":%" PRIu64 ",\"sent_utc\":\"%s\",\"stage\":\"%s\"}",
        applied_mono_ms,
        cfg->key_id,
        mac_hex,
        command_id,
        cfg->peer_id,
        event_id,
        cfg->peer_id,
        reason,
        receipt_id,
        revision,
        applied_mono_ms,
        utc_iso,
        stage
    );
    if (n_out <= 0 || (size_t)n_out >= buf_cap || (size_t)n_out > CLAWX_LIGHT_MAX_MSG_BYTES) {
        return -1;
    }
    return n_out;
}

void clawx_light_state_init(clawx_light_state_t *st) {
    if (!st) {
        return;
    }
    memset(st, 0, sizeof(*st));
}

clawx_light_status_t clawx_light_apply_action(
    const clawx_light_config_t *cfg,
    clawx_light_state_t *st,
    const clawx_action_t *action,
    const char *command_id,
    uint64_t now_mono_ms,
    const char *utc_iso,
    clawx_light_result_t *res_out,
    char *receipt_buf,
    size_t receipt_cap
) {
    char body[256];
    char req[2048];
    char resp[2048];
    char rcpt_id[64];
    struct in_addr ip_check;
    const char *reason = "applied";
    uint32_t timeout_ms;
    uint32_t max_attempts;
    uint32_t backoff_ms;
    uint32_t attempt;
    uint32_t wire_rev;
    int body_len;
    int req_len;
    int http_code = 0;
    clawx_light_status_t status = CLAWX_LIGHT_ERR_CONFIG;
    clawx_light_result_t res;

    memset(&res, 0, sizeof(res));
    if (receipt_buf && receipt_cap > 0) {
        receipt_buf[0] = '\0';
    }

    if (!cfg || !st || !action || !command_id || !utc_iso ||
        !is_safe_token(cfg->host_ip) || inet_pton(AF_INET, cfg->host_ip, &ip_check) != 1 ||
        cfg->port == 0 || !is_safe_path_token(cfg->target_id) || !is_safe_path_token(cfg->auth_token)) {
        goto reject_config;
    }

    timeout_ms = cfg->timeout_ms;
    if (timeout_ms < 100U) {
        timeout_ms = 100U;
    } else if (timeout_ms > 5000U) {
        timeout_ms = 5000U;
    }
    max_attempts = (cfg->max_retries > 3U ? 3U : cfg->max_retries) + 1U;
    backoff_ms = (cfg->backoff_ms > 500U) ? 500U : cfg->backoff_ms;

    if (cfg->backend == CLAWX_LIGHT_BACKEND_HUE) {
        if (action->state == CLAWX_STATE_NORMAL) {
            body_len = snprintf(body, sizeof(body), "{\"on\":false,\"alert\":\"none\"}");
            reason = "light_cleared";
        } else if (action->urgent || action->state == CLAWX_STATE_WARNING_2) {
            body_len = snprintf(body, sizeof(body), "{\"on\":true,\"bri\":254,\"hue\":0,\"sat\":254,\"alert\":\"lselect\"}");
            reason = "light_warning_2_urgent";
        } else if (action->classification == CLAWX_CLASS_WEATHER) {
            body_len = snprintf(body, sizeof(body), "{\"on\":true,\"bri\":200,\"hue\":10000,\"sat\":220,\"alert\":\"none\"}");
            reason = "light_weather_amber";
        } else {
            body_len = snprintf(body, sizeof(body), "{\"on\":true,\"bri\":254,\"hue\":3500,\"sat\":254,\"alert\":\"select\"}");
            reason = "light_room_incident";
        }
        if (body_len <= 0 || (size_t)body_len >= sizeof(body)) {
            goto reject_config;
        }
        req_len = snprintf(
            req,
            sizeof(req),
            "PUT /api/%s/lights/%s/state HTTP/1.1\r\n"
            "Host: %s:%u\r\n"
            "Content-Type: application/json\r\n"
            "Content-Length: %d\r\n"
            "Connection: close\r\n\r\n%s",
            cfg->auth_token,
            cfg->target_id,
            cfg->host_ip,
            (unsigned)cfg->port,
            body_len,
            body
        );
    } else {
        const char *svc;
        if (action->state == CLAWX_STATE_NORMAL) {
            svc = "turn_off";
            body_len = snprintf(body, sizeof(body), "{\"entity_id\":\"%s\"}", cfg->target_id);
            reason = "light_cleared";
        } else if (action->urgent || action->state == CLAWX_STATE_WARNING_2) {
            svc = "turn_on";
            body_len = snprintf(
                body,
                sizeof(body),
                "{\"entity_id\":\"%s\",\"rgb_color\":[255,16,16],\"brightness\":255}",
                cfg->target_id
            );
            reason = "light_warning_2_urgent";
        } else if (action->classification == CLAWX_CLASS_WEATHER) {
            svc = "turn_on";
            body_len = snprintf(
                body,
                sizeof(body),
                "{\"entity_id\":\"%s\",\"rgb_color\":[255,190,40],\"brightness\":200}",
                cfg->target_id
            );
            reason = "light_weather_amber";
        } else {
            svc = "turn_on";
            body_len = snprintf(
                body,
                sizeof(body),
                "{\"entity_id\":\"%s\",\"rgb_color\":[255,64,16],\"brightness\":255}",
                cfg->target_id
            );
            reason = "light_room_incident";
        }
        if (body_len <= 0 || (size_t)body_len >= sizeof(body)) {
            goto reject_config;
        }
        req_len = snprintf(
            req,
            sizeof(req),
            "POST /api/services/light/%s HTTP/1.1\r\n"
            "Host: %s:%u\r\n"
            "Authorization: Bearer %s\r\n"
            "Content-Type: application/json\r\n"
            "Content-Length: %d\r\n"
            "Connection: close\r\n\r\n%s",
            svc,
            cfg->host_ip,
            (unsigned)cfg->port,
            cfg->auth_token,
            body_len,
            body
        );
    }

    if (req_len <= 0 || (size_t)req_len >= sizeof(req)) {
        goto reject_config;
    }

    for (attempt = 1; attempt <= max_attempts; ++attempt) {
        status = http_request_bounded(
            cfg->host_ip,
            cfg->port,
            req,
            (size_t)req_len,
            timeout_ms,
            &http_code,
            resp,
            sizeof(resp)
        );
        if (status == CLAWX_LIGHT_OK &&
            cfg->backend == CLAWX_LIGHT_BACKEND_HUE &&
            hue_body_has_error(resp)) {
            status = CLAWX_LIGHT_ERR_API;
        }
        if (status == CLAWX_LIGHT_OK) {
            break;
        }
        /* Do not retry permanent 4xx client/auth errors, config errors, or Hue API rejections. */
        if (status == CLAWX_LIGHT_ERR_CONFIG || status == CLAWX_LIGHT_ERR_API ||
            (http_code >= 400 && http_code < 500)) {
            break;
        }
        if (attempt < max_attempts) {
            sleep_bounded_ms(backoff_ms);
        }
    }

    res.status = status;
    res.http_status = http_code;
    res.attempts = (attempt <= max_attempts) ? attempt : max_attempts;

    if (status == CLAWX_LIGHT_OK) {
        st->online = true;
        st->consecutive_failures = 0;
        st->total_applied += 1;
        snprintf(res.stage, sizeof(res.stage), "applied");
        snprintf(res.reason, sizeof(res.reason), "%s", reason);
    } else {
        st->online = false;
        st->consecutive_failures += 1;
        st->total_rejected += 1;
        snprintf(res.stage, sizeof(res.stage), "rejected");
        if (status == CLAWX_LIGHT_ERR_TIMEOUT) {
            snprintf(res.reason, sizeof(res.reason), "bridge_timeout");
        } else if (status == CLAWX_LIGHT_ERR_CONNECT) {
            snprintf(res.reason, sizeof(res.reason), "bridge_unreachable");
        } else if (status == CLAWX_LIGHT_ERR_API) {
            snprintf(res.reason, sizeof(res.reason), "hue_api_error");
        } else if (status == CLAWX_LIGHT_ERR_CONFIG) {
            snprintf(res.reason, sizeof(res.reason), "invalid_config");
        } else if (http_code > 0) {
            snprintf(res.reason, sizeof(res.reason), "http_%d", http_code);
        } else {
            snprintf(res.reason, sizeof(res.reason), "http_error");
        }
    }

    wire_rev = (action->revision > 0) ? action->revision : 1U;
    st->receipt_seq += 1;
    snprintf(rcpt_id, sizeof(rcpt_id), "rcpt-light-ev%" PRIu32 "-rev%" PRIu32 "-%" PRIu32 "-%" PRIu64,
             action->event_id, wire_rev, st->receipt_seq, now_mono_ms);

    if (receipt_buf && receipt_cap > 0 && cfg->peer_id && cfg->key_id &&
        cfg->hmac_secret && cfg->hmac_secret[0] != '\0') {
        (void)format_signed_receipt(
            receipt_buf,
            receipt_cap,
            cfg,
            rcpt_id,
            command_id,
            action->event_id,
            wire_rev,
            res.stage,
            now_mono_ms,
            utc_iso,
            res.reason
        );
    }

    if (res_out) {
        *res_out = res;
    }
    return status;

reject_config:
    if (st) {
        st->total_rejected += 1;
    }
    res.status = CLAWX_LIGHT_ERR_CONFIG;
    snprintf(res.stage, sizeof(res.stage), "rejected");
    snprintf(res.reason, sizeof(res.reason), "invalid_config");
    if (res_out) {
        *res_out = res;
    }
    return CLAWX_LIGHT_ERR_CONFIG;
}
