#if !defined(__QNX__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "sensor_ingress.h"

#include <arpa/inet.h>
#include <errno.h>
#include <inttypes.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "hmac_sha256.h"

static bool is_lower_hex(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}

static bool is_safe_json_token(const char *s) {
    if (!s || s[0] == '\0') {
        return false;
    }
    while (*s != '\0') {
        unsigned char c = (unsigned char)*s;
        if (c < 0x20 || c == '"' || c == '\\') {
            return false;
        }
        s++;
    }
    return true;
}

static const char *skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        p++;
    }
    return p;
}

static const char *skip_json_string(const char *p) {
    if (*p != '"') {
        return NULL;
    }
    p++;
    while (*p != '\0') {
        if (*p == '\\') {
            p++;
            if (*p == '\0') {
                return NULL;
            }
            p++;
            continue;
        }
        if (*p == '"') {
            return p + 1;
        }
        p++;
    }
    return NULL;
}

static const char *skip_json_value(const char *p) {
    int depth = 0;
    p = skip_ws(p);
    if (*p == '"') {
        return skip_json_string(p);
    }
    if (*p == '{' || *p == '[') {
        depth = 1;
        p++;
        while (*p != '\0' && depth > 0) {
            if (*p == '"') {
                p = skip_json_string(p);
                if (!p) {
                    return NULL;
                }
                continue;
            }
            if (*p == '{' || *p == '[') {
                depth++;
            } else if (*p == '}' || *p == ']') {
                depth--;
            }
            p++;
        }
        return (depth == 0) ? p : NULL;
    }
    while (*p != '\0' && *p != ',' && *p != '}' && *p != ']' &&
           *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
        p++;
    }
    return p;
}

/* Depth-aware JSON object member lookup: matches key strictly at depth 1 of obj. */
static const char *json_find_field(const char *obj, const char *key, const char **key_start_out) {
    size_t key_len = strlen(key);
    const char *p = skip_ws(obj);

    if (*p != '{') {
        return NULL;
    }
    p = skip_ws(p + 1);
    while (*p != '\0' && *p != '}') {
        const char *k_start;
        const char *k_end;
        size_t k_len;

        if (*p != '"') {
            return NULL;
        }
        k_start = p;
        k_end = skip_json_string(p);
        if (!k_end) {
            return NULL;
        }
        k_len = (size_t)((k_end - 1) - (k_start + 1));

        p = skip_ws(k_end);
        if (*p != ':') {
            return NULL;
        }
        p = skip_ws(p + 1);

        if (k_len == key_len && memcmp(k_start + 1, key, key_len) == 0) {
            if (key_start_out) {
                *key_start_out = k_start;
            }
            return p;
        }

        p = skip_json_value(p);
        if (!p) {
            return NULL;
        }
        p = skip_ws(p);
        if (*p == ',') {
            p = skip_ws(p + 1);
        } else if (*p != '}') {
            return NULL;
        }
    }
    return NULL;
}

static bool extract_json_str_in(const char *obj, const char *key, char *dst, size_t dst_cap) {
    const char *p = json_find_field(obj, key, NULL);
    size_t i = 0;

    if (!p || *p != '"') {
        return false;
    }
    p++;
    while (*p != '\0' && *p != '"') {
        if (*p == '\\') {
            p++;
            if (*p == '\0' || i + 1 >= dst_cap) {
                return false;
            }
            if (*p == '"' || *p == '\\' || *p == '/') {
                dst[i++] = *p++;
            } else {
                return false;
            }
            continue;
        }
        if ((unsigned char)*p < 0x20 || i + 1 >= dst_cap) {
            return false;
        }
        dst[i++] = *p++;
    }
    if (*p != '"') {
        return false;
    }
    dst[i] = '\0';
    return i > 0;
}

static bool extract_json_u64_in(const char *obj, const char *key, uint64_t *val) {
    const char *p = json_find_field(obj, key, NULL);
    char *end = NULL;
    unsigned long long parsed;

    if (!p || *p < '0' || *p > '9') {
        return false;
    }
    errno = 0;
    parsed = strtoull(p, &end, 10);
    if (errno != 0 || end == p) {
        return false;
    }
    end = (char *)skip_ws(end);
    if (*end != ',' && *end != '}') {
        return false;
    }
    *val = (uint64_t)parsed;
    return true;
}

/* Parses a signed decimal number (e.g. "27.4" or "-3.25") into exact milli-units without float drift. */
static bool extract_json_milli_in(const char *obj, const char *key, int32_t *out_mc) {
    const char *p = json_find_field(obj, key, NULL);
    int sign = 1;
    int64_t whole = 0;
    int64_t frac = 0;
    int frac_digits = 0;
    bool has_digit = false;

    if (!p) {
        return false;
    }
    if (*p == '-') {
        sign = -1;
        p++;
    }
    while (*p >= '0' && *p <= '9') {
        has_digit = true;
        if (whole > 200000) {
            return false;
        }
        whole = whole * 10 + (*p - '0');
        p++;
    }
    if (!has_digit) {
        return false;
    }
    if (*p == '.') {
        bool has_frac = false;
        p++;
        while (*p >= '0' && *p <= '9') {
            has_frac = true;
            if (frac_digits < 3) {
                frac = frac * 10 + (*p - '0');
                frac_digits++;
            }
            p++;
        }
        if (!has_frac) {
            return false;
        }
    }
    p = skip_ws(p);
    if (*p != ',' && *p != '}') {
        return false;
    }
    while (frac_digits < 3) {
        frac *= 10;
        frac_digits++;
    }
    *out_mc = (int32_t)(sign * (whole * 1000 + frac));
    return true;
}

/* Strips "mac":"<64-hex>" strictly inside the top-level canonical auth object to recover signing bytes. */
static bool verify_canonical_hmac(const char *frame, size_t frame_len, const char *secret) {
    char signing_buf[CLAWX_MAX_MSG_BYTES + 1];
    char expected_hex[CLAWX_SHA256_HEX_LEN + 1];
    const char *auth_obj;
    const char *mac_key_start = NULL;
    const char *mac_val;
    const char *mac_hex;
    const char *remove_start;
    const char *remove_end;
    size_t prefix_len;
    size_t suffix_offset;
    size_t suffix_len;
    size_t i;

    if (frame_len == 0 || frame_len > CLAWX_MAX_MSG_BYTES || !secret) {
        return false;
    }
    auth_obj = json_find_field(frame, "auth", NULL);
    if (!auth_obj || *auth_obj != '{') {
        return false;
    }
    mac_val = json_find_field(auth_obj, "mac", &mac_key_start);
    if (!mac_val || !mac_key_start || *mac_val != '"') {
        return false;
    }
    mac_hex = mac_val + 1;
    if ((size_t)(mac_hex - frame) + CLAWX_SHA256_HEX_LEN + 1 > frame_len ||
        mac_hex[CLAWX_SHA256_HEX_LEN] != '"') {
        return false;
    }
    for (i = 0; i < CLAWX_SHA256_HEX_LEN; i++) {
        if (!is_lower_hex(mac_hex[i])) {
            return false;
        }
    }

    remove_start = mac_key_start;
    remove_end = mac_hex + CLAWX_SHA256_HEX_LEN + 1;
    if (remove_start > auth_obj && remove_start[-1] == ',') {
        remove_start--;
    } else if (*remove_end == ',') {
        remove_end++;
    } else {
        return false;
    }

    prefix_len = (size_t)(remove_start - frame);
    suffix_offset = (size_t)(remove_end - frame);
    suffix_len = frame_len - suffix_offset;
    if (prefix_len + suffix_len > CLAWX_MAX_MSG_BYTES) {
        return false;
    }

    memcpy(signing_buf, frame, prefix_len);
    memcpy(signing_buf + prefix_len, frame + suffix_offset, suffix_len);
    signing_buf[prefix_len + suffix_len] = '\0';

    clawx_hmac_sha256_hex(
        (const uint8_t *)secret,
        strlen(secret),
        (const uint8_t *)signing_buf,
        prefix_len + suffix_len,
        expected_hex
    );
    return clawx_ct_eq_hex(mac_hex, expected_hex, CLAWX_SHA256_HEX_LEN);
}

clawx_ingress_status_t clawx_parse_and_verify_obs(
    const char *frame,
    size_t frame_len,
    const clawx_peer_auth_t *auth,
    clawx_parsed_obs_t *out
) {
    char copy[CLAWX_MAX_MSG_BYTES + 1];
    char version[16];
    char kind[32];
    char peer_id[64];
    char device_id[64];
    char entity_id[64];
    char scope[16];
    char quality[24];
    char key_id[64];
    char scheme[24];
    const char *auth_obj;
    const char *readings_obj;
    uint64_t seq = 0;
    uint64_t obs_ms = 0;
    uint64_t sent_ms = 0;
    uint64_t ttl_ms = 0;

    if (!frame || !auth || !out || !auth->peer_id || !auth->entity_id || !auth->key_id || !auth->secret) {
        return CLAWX_INGRESS_ERR_PARSE;
    }
    if (frame_len == 0 || frame_len > CLAWX_MAX_MSG_BYTES) {
        return CLAWX_INGRESS_ERR_SIZE;
    }
    if (memchr(frame, '\0', frame_len) != NULL) {
        return CLAWX_INGRESS_ERR_PARSE;
    }

    memcpy(copy, frame, frame_len);
    copy[frame_len] = '\0';
    memset(out, 0, sizeof(*out));

    auth_obj = json_find_field(copy, "auth", NULL);
    readings_obj = json_find_field(copy, "readings", NULL);
    if (!auth_obj || *auth_obj != '{' || !readings_obj || *readings_obj != '{') {
        return CLAWX_INGRESS_ERR_PARSE;
    }

    if (!extract_json_str_in(copy, "schema_version", version, sizeof(version)) || strcmp(version, "1.0.0") != 0 ||
        !extract_json_str_in(copy, "kind", kind, sizeof(kind)) || strcmp(kind, "sensor_observation") != 0 ||
        !extract_json_str_in(copy, "peer_id", peer_id, sizeof(peer_id)) ||
        !extract_json_str_in(copy, "device_id", device_id, sizeof(device_id)) ||
        !extract_json_str_in(copy, "entity_id", entity_id, sizeof(entity_id)) ||
        !extract_json_str_in(copy, "location_scope", scope, sizeof(scope)) ||
        !extract_json_str_in(copy, "quality", quality, sizeof(quality)) ||
        !extract_json_str_in(copy, "boot_id", out->obs.boot_id, sizeof(out->obs.boot_id)) ||
        !extract_json_str_in(auth_obj, "key_id", key_id, sizeof(key_id)) ||
        !extract_json_str_in(auth_obj, "scheme", scheme, sizeof(scheme)) ||
        !extract_json_u64_in(copy, "seq", &seq) || seq == 0 || seq > UINT32_MAX ||
        !extract_json_u64_in(copy, "observed_mono_ms", &obs_ms) ||
        !extract_json_u64_in(copy, "sent_mono_ms", &sent_ms) ||
        !extract_json_u64_in(copy, "freshness_ttl_ms", &ttl_ms) || ttl_ms == 0) {
        return CLAWX_INGRESS_ERR_PARSE;
    }

    if (strcmp(scope, "indoor") == 0) {
        out->is_outdoor = false;
    } else if (strcmp(scope, "outdoor") == 0) {
        out->is_outdoor = true;
    } else {
        return CLAWX_INGRESS_ERR_PARSE;
    }

    if (strcmp(scheme, "hmac-sha256") != 0 ||
        strcmp(key_id, auth->key_id) != 0 ||
        strcmp(peer_id, auth->peer_id) != 0) {
        return CLAWX_INGRESS_ERR_AUTH;
    }
    if (strcmp(peer_id, device_id) != 0 && strncmp(peer_id, "adapter.", 8) != 0) {
        return CLAWX_INGRESS_ERR_AUTH;
    }
    if (strcmp(entity_id, auth->entity_id) != 0) {
        return CLAWX_INGRESS_ERR_ENTITY;
    }
    if (!verify_canonical_hmac(copy, frame_len, auth->secret)) {
        return CLAWX_INGRESS_ERR_AUTH;
    }

    if (strcmp(quality, "ok") == 0) {
        out->obs.quality = CLAWX_QUALITY_OK;
    } else if (strcmp(quality, "degraded") == 0) {
        out->obs.quality = CLAWX_QUALITY_DEGRADED;
    } else if (strcmp(quality, "unavailable") == 0) {
        out->obs.quality = CLAWX_QUALITY_UNAVAILABLE;
    } else {
        return CLAWX_INGRESS_ERR_PARSE;
    }

    if (out->obs.quality != CLAWX_QUALITY_UNAVAILABLE) {
        if (!extract_json_milli_in(readings_obj, "temp_c", &out->obs.temp_mc)) {
            return CLAWX_INGRESS_ERR_PARSE;
        }
        (void)extract_json_milli_in(readings_obj, "humidity_pct", &out->humidity_mpct);
    }

    out->obs.seq = (uint32_t)seq;
    out->obs.observed_ms = obs_ms;
    out->sent_mono_ms = sent_ms;
    out->obs.freshness_ttl_ms = ttl_ms;
    return CLAWX_INGRESS_OK;
}

void clawx_ingress_apply_obs(
    clawx_engine_t *eng,
    const clawx_parsed_obs_t *parsed,
    uint64_t now_ms,
    clawx_output_t *out
) {
    clawx_obs_t local_obs;
    uint64_t age_ms = 0;

    if (!eng || !parsed || !out) {
        return;
    }

    local_obs = parsed->obs;
    if (parsed->sent_mono_ms >= parsed->obs.observed_ms) {
        age_ms = parsed->sent_mono_ms - parsed->obs.observed_ms;
    }

    /* Translate sender monotonic age into QNX local CLOCK_MONOTONIC domain without extending TTL. */
    if (age_ms > local_obs.freshness_ttl_ms) {
        local_obs.quality = CLAWX_QUALITY_UNAVAILABLE;
        local_obs.observed_ms = (now_ms >= age_ms) ? (now_ms - age_ms) : 0;
    } else if (now_ms >= age_ms) {
        local_obs.observed_ms = now_ms - age_ms;
    } else {
        uint64_t deficit = age_ms - now_ms;
        local_obs.observed_ms = 0;
        if (deficit >= local_obs.freshness_ttl_ms) {
            local_obs.quality = CLAWX_QUALITY_UNAVAILABLE;
        } else {
            local_obs.freshness_ttl_ms -= deficit;
        }
    }

    if (parsed->is_outdoor) {
        clawx_on_outdoor_obs(eng, &local_obs, now_ms, out);
    } else {
        clawx_on_indoor_obs(eng, &local_obs, now_ms, out);
    }
}

void clawx_ingress_check_stale(
    clawx_engine_t *eng,
    uint64_t now_ms,
    clawx_output_t *out
) {
    clawx_output_t outdoor_out;

    if (!eng || !out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (eng->outdoor.seen && eng->outdoor.fresh &&
        now_ms > eng->outdoor.observed_ms &&
        (now_ms - eng->outdoor.observed_ms) > eng->outdoor.freshness_ttl_ms) {
        clawx_on_timer(eng, CLAWX_TIMER_OUTDOOR_STALE, eng->event_id, now_ms, &outdoor_out);
    }
    if (eng->indoor.seen && eng->indoor.fresh &&
        now_ms > eng->indoor.observed_ms &&
        (now_ms - eng->indoor.observed_ms) > eng->indoor.freshness_ttl_ms) {
        clawx_on_timer(eng, CLAWX_TIMER_INDOOR_STALE, eng->event_id, now_ms, out);
    }
}

int clawx_format_signed_obs(
    char *buf,
    size_t buf_cap,
    const clawx_peer_auth_t *auth,
    const char *boot_id,
    uint32_t seq,
    uint64_t observed_mono_ms,
    const char *utc_iso,
    uint64_t freshness_ttl_ms,
    int32_t temp_mc,
    int32_t humidity_pct
) {
    char unsigned_msg[CLAWX_MAX_MSG_BYTES + 1];
    char temp_str[24];
    char mac_hex[CLAWX_SHA256_HEX_LEN + 1];
    int64_t abs_mc = (temp_mc < 0) ? -(int64_t)temp_mc : (int64_t)temp_mc;
    int64_t tenths = (abs_mc + 50) / 100;
    int n_uns;
    int n_out;

    if (!buf || !auth || !is_safe_json_token(auth->key_id) || !is_safe_json_token(auth->peer_id) ||
        !is_safe_json_token(auth->entity_id) || !auth->secret || !is_safe_json_token(boot_id) ||
        !is_safe_json_token(utc_iso)) {
        return -1;
    }

    if ((tenths % 10) == 0) {
        snprintf(
            temp_str,
            sizeof(temp_str),
            "%s%" PRId64,
            (temp_mc < 0 && tenths > 0) ? "-" : "",
            tenths / 10
        );
    } else {
        snprintf(
            temp_str,
            sizeof(temp_str),
            "%s%" PRId64 ".%" PRId64,
            (temp_mc < 0) ? "-" : "",
            tenths / 10,
            tenths % 10
        );
    }

    /* Sorted keys match protocol/v1 canonical UTF-8 JSON identically across C, Python, and Node. */
    n_uns = snprintf(
        unsigned_msg,
        sizeof(unsigned_msg),
        "{\"auth\":{\"key_id\":\"%s\",\"scheme\":\"hmac-sha256\"},"
        "\"boot_id\":\"%s\",\"device_id\":\"%s\",\"entity_id\":\"%s\","
        "\"freshness_ttl_ms\":%" PRIu64 ",\"kind\":\"sensor_observation\","
        "\"locality\":\"local_lan\",\"location_scope\":\"indoor\","
        "\"observed_mono_ms\":%" PRIu64 ",\"observed_utc\":\"%s\","
        "\"peer_id\":\"%s\",\"quality\":\"ok\","
        "\"readings\":{\"humidity_pct\":%d,\"temp_c\":%s},"
        "\"schema_version\":\"1.0.0\",\"sent_mono_ms\":%" PRIu64 ","
        "\"sent_utc\":\"%s\",\"seq\":%" PRIu32 ","
        "\"units\":{\"humidity_pct\":\"%%RH\",\"temp_c\":\"degC\"}}",
        auth->key_id,
        boot_id,
        auth->peer_id,
        auth->entity_id,
        freshness_ttl_ms,
        observed_mono_ms,
        utc_iso,
        auth->peer_id,
        (int)humidity_pct,
        temp_str,
        observed_mono_ms,
        utc_iso,
        seq
    );
    if (n_uns <= 0 || (size_t)n_uns >= sizeof(unsigned_msg)) {
        return -1;
    }

    clawx_hmac_sha256_hex(
        (const uint8_t *)auth->secret,
        strlen(auth->secret),
        (const uint8_t *)unsigned_msg,
        (size_t)n_uns,
        mac_hex
    );

    n_out = snprintf(
        buf,
        buf_cap,
        "{\"auth\":{\"key_id\":\"%s\",\"mac\":\"%s\",\"scheme\":\"hmac-sha256\"},"
        "\"boot_id\":\"%s\",\"device_id\":\"%s\",\"entity_id\":\"%s\","
        "\"freshness_ttl_ms\":%" PRIu64 ",\"kind\":\"sensor_observation\","
        "\"locality\":\"local_lan\",\"location_scope\":\"indoor\","
        "\"observed_mono_ms\":%" PRIu64 ",\"observed_utc\":\"%s\","
        "\"peer_id\":\"%s\",\"quality\":\"ok\","
        "\"readings\":{\"humidity_pct\":%d,\"temp_c\":%s},"
        "\"schema_version\":\"1.0.0\",\"sent_mono_ms\":%" PRIu64 ","
        "\"sent_utc\":\"%s\",\"seq\":%" PRIu32 ","
        "\"units\":{\"humidity_pct\":\"%%RH\",\"temp_c\":\"degC\"}}",
        auth->key_id,
        mac_hex,
        boot_id,
        auth->peer_id,
        auth->entity_id,
        freshness_ttl_ms,
        observed_mono_ms,
        utc_iso,
        auth->peer_id,
        (int)humidity_pct,
        temp_str,
        observed_mono_ms,
        utc_iso,
        seq
    );
    if (n_out <= 0 || (size_t)n_out >= buf_cap || (size_t)n_out > CLAWX_MAX_MSG_BYTES) {
        return -1;
    }
    return n_out;
}

int clawx_udp_bind(const char *bind_ip, uint16_t port, uint16_t *bound_port_out) {
    int fd;
    int one = 1;
    struct sockaddr_in addr;
    socklen_t len = sizeof(addr);

    fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        return -1;
    }
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (!bind_ip || strcmp(bind_ip, "0.0.0.0") == 0) {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    } else if (inet_pton(AF_INET, bind_ip, &addr.sin_addr) != 1) {
        close(fd);
        return -1;
    }

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }

    if (bound_port_out) {
        memset(&addr, 0, sizeof(addr));
        if (getsockname(fd, (struct sockaddr *)&addr, &len) == 0) {
            *bound_port_out = ntohs(addr.sin_port);
        }
    }
    return fd;
}

int clawx_udp_poll_step(
    int sock_fd,
    int timeout_ms,
    const clawx_peer_auth_t *auth,
    clawx_engine_t *eng,
    uint64_t now_ms,
    clawx_output_t *out,
    clawx_ingress_status_t *status_out
) {
    struct pollfd pfd;
    char pkt[CLAWX_MAX_MSG_BYTES + 2];
    ssize_t n;
    int rc;
    clawx_parsed_obs_t parsed;
    clawx_ingress_status_t st;

    if (!auth || !eng || !out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    if (status_out) {
        *status_out = CLAWX_INGRESS_OK;
    }

    pfd.fd = sock_fd;
    pfd.events = POLLIN;
    pfd.revents = 0;

    rc = poll(&pfd, 1, timeout_ms);
    if (rc < 0) {
        return (errno == EINTR) ? 0 : -1;
    }
    if (rc == 0) {
        clawx_ingress_check_stale(eng, now_ms, out);
        return 0;
    }

    n = recvfrom(sock_fd, pkt, sizeof(pkt), 0, NULL, NULL);
    if (n <= 0) {
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK || errno == ECONNREFUSED)) {
            clawx_ingress_check_stale(eng, now_ms, out);
            return 0;
        }
        return -1;
    }
    if ((size_t)n > CLAWX_MAX_MSG_BYTES) {
        if (status_out) {
            *status_out = CLAWX_INGRESS_ERR_SIZE;
        }
        clawx_ingress_check_stale(eng, now_ms, out);
        return 1;
    }

    st = clawx_parse_and_verify_obs(pkt, (size_t)n, auth, &parsed);
    if (status_out) {
        *status_out = st;
    }
    if (st != CLAWX_INGRESS_OK) {
        clawx_ingress_check_stale(eng, now_ms, out);
        return 1;
    }

    clawx_ingress_apply_obs(eng, &parsed, now_ms, out);
    return 1;
}
