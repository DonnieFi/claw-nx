#if !defined(__QNX__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "buoy_bridge.h"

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

static bool verify_canonical_hmac(const char *frame, size_t frame_len, const char *secret) {
    char signing_buf[CLAWX_BUOY_MAX_MSG_BYTES + 1];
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

    if (frame_len == 0 || frame_len > CLAWX_BUOY_MAX_MSG_BYTES || !secret) {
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
    for (i = 0; i < CLAWX_SHA256_HEX_LEN; ++i) {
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
    if (prefix_len + suffix_len > CLAWX_BUOY_MAX_MSG_BYTES) {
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

static const char *level_name(clawx_state_t st) {
    switch (st) {
    case CLAWX_STATE_NORMAL:              return "normal";
    case CLAWX_STATE_UNAVAILABLE:         return "unavailable";
    case CLAWX_STATE_WARNING_1:           return "warning_1";
    case CLAWX_STATE_WARNING_1_ESCALATED: return "warning_1_escalated";
    case CLAWX_STATE_WARNING_2:           return "warning_2";
    default:                              return "normal";
    }
}

static const char *class_name(clawx_classification_t cls) {
    switch (cls) {
    case CLAWX_CLASS_ROOM_INCIDENT: return "room_incident";
    case CLAWX_CLASS_WEATHER:       return "weather";
    case CLAWX_CLASS_UNKNOWN:       return "unknown";
    case CLAWX_CLASS_NONE:
    default:                        return "none";
    }
}

bool clawx_is_buoy_action(clawx_action_kind_t kind) {
    return kind == CLAWX_ACT_BUOY_ALERT ||
           kind == CLAWX_ACT_BUOY_ACK_SYNC ||
           kind == CLAWX_ACT_BUOY_CLEAR ||
           kind == CLAWX_ACT_BUOY_UNAVAILABLE ||
           kind == CLAWX_ACT_BUOY_PERSONALITY;
}

/* Pure UTC ISO-8601 offset helper (Howard Hinnant civil-days math; rejects pre-1970 / overflow). */
static void offset_utc_iso(const char *base_iso, uint64_t add_sec, char *out, size_t out_cap) {
    int y, m, d, H, M, S;
    int64_t days, z, era, yoe, doy, mp;
    uint64_t total_sec, rem_sec;
    unsigned doe;

    if (!base_iso || sscanf(base_iso, "%d-%d-%dT%d:%d:%dZ", &y, &m, &d, &H, &M, &S) != 6 ||
        y < 1970 || y > 9998 || m < 1 || m > 12 || d < 1 || d > 31 ||
        H < 0 || H > 23 || M < 0 || M > 59 || S < 0 || S > 59) {
        snprintf(out, out_cap, "1970-01-01T00:00:15Z");
        return;
    }
    if (m <= 2) {
        y -= 1;
    }
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = (int64_t)y - era * 400;
    doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    doe = (unsigned)(yoe * 365 + yoe / 4 - yoe / 100 + doy);
    days = era * 146097 + (int64_t)doe - 719468;
    if (days < 0) {
        snprintf(out, out_cap, "1970-01-01T00:00:15Z");
        return;
    }

    total_sec = ((uint64_t)days * 86400ULL) + ((uint64_t)H * 3600ULL) +
                ((uint64_t)M * 60ULL) + (uint64_t)S + add_sec;
    days = (int64_t)(total_sec / 86400ULL);
    rem_sec = total_sec % 86400ULL;

    z = days + 719468;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = (unsigned)(z - era * 146097);
    yoe = (int64_t)((doe - doe / 1460 + doe / 36524 - doe / 146096) / 365);
    y = (int)(yoe + era * 400);
    doy = (int64_t)doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    d = (int)(doy - (153 * mp + 2) / 5 + 1);
    m = (int)(mp + (mp < 10 ? 3 : -9));
    if (m <= 2) {
        y += 1;
    }
    if (y > 9999) {
        y = 9999;
    }
    H = (int)(rem_sec / 3600ULL);
    M = (int)((rem_sec % 3600ULL) / 60ULL);
    S = (int)(rem_sec % 60ULL);
    snprintf(
        out,
        out_cap,
        "%04u-%02u-%02uT%02u:%02u:%02uZ",
        (unsigned)y,
        (unsigned)m,
        (unsigned)d,
        (unsigned)H,
        (unsigned)M,
        (unsigned)S
    );
}

void clawx_buoy_hub_init(clawx_buoy_hub_t *hub, const clawx_qnx_signer_t *signer) {
    if (!hub) {
        return;
    }
    memset(hub, 0, sizeof(*hub));
    if (signer) {
        hub->signer = *signer;
    }
}

bool clawx_buoy_hub_add(
    clawx_buoy_hub_t *hub,
    const char *peer_id,
    const char *entity_id,
    const char *key_id,
    const char *secret,
    const char *ip,
    uint16_t port
) {
    clawx_buoy_peer_t *b;
    if (!hub || hub->buoy_count >= CLAWX_MAX_BUOYS ||
        !is_safe_json_token(peer_id) || !is_safe_json_token(entity_id) ||
        !is_safe_json_token(key_id) || !secret || !ip || port == 0) {
        return false;
    }
    b = &hub->buoys[hub->buoy_count++];
    memset(b, 0, sizeof(*b));
    b->peer_id = peer_id;
    b->entity_id = entity_id;
    b->key_id = key_id;
    b->secret = secret;
    b->ip = ip;
    b->port = port;
    return true;
}

int clawx_buoy_format_cmd(
    char *buf,
    size_t buf_cap,
    const clawx_qnx_signer_t *signer,
    const clawx_buoy_peer_t *buoy,
    const clawx_action_t *action,
    uint64_t now_ms,
    const char *issued_utc,
    const char *expires_utc
) {
    char unsigned_msg[CLAWX_BUOY_MAX_MSG_BYTES + 1];
    char mac_hex[CLAWX_SHA256_HEX_LEN + 1];
    char cmd_id[112];
    char idem_key[128];
    char params_json[448];
    char computed_exp_utc[32];
    const char *act_name = NULL;
    const char *exp_utc_use;
    uint32_t wire_rev;
    uint64_t expires_ms = now_ms + 15000ULL;
    int n_uns;
    int n_out;

    if (!buf || !signer || !is_safe_json_token(signer->peer_id) || !is_safe_json_token(signer->key_id) ||
        !signer->secret || !buoy || !is_safe_json_token(buoy->peer_id) || !is_safe_json_token(buoy->entity_id) ||
        !action || !is_safe_json_token(issued_utc)) {
        return -1;
    }

    /* protocol/v1 requires actuator_command & command_receipt revision >= 1 (even for NORMAL <-> UNAVAILABLE). */
    wire_rev = (action->revision > 0) ? action->revision : 1U;

    if (action->deadline_ms > now_ms) {
        expires_ms = action->deadline_ms;
    }
    if (expires_utc && expires_utc[0] != '\0') {
        if (!is_safe_json_token(expires_utc)) {
            return -1;
        }
        exp_utc_use = expires_utc;
    } else {
        uint64_t delta_s = (expires_ms - now_ms + 999ULL) / 1000ULL;
        offset_utc_iso(issued_utc, delta_s > 0 ? delta_s : 15ULL, computed_exp_utc, sizeof(computed_exp_utc));
        exp_utc_use = computed_exp_utc;
    }

    switch (action->kind) {
    case CLAWX_ACT_BUOY_ALERT:
        act_name = "display_alert";
        snprintf(
            params_json,
            sizeof(params_json),
            "{\"ack_deadline_mono_ms\":%" PRIu64 ",\"classification\":\"%s\",\"level\":\"%s\",\"mascot\":\"%s\"}",
            action->deadline_ms,
            class_name(action->classification),
            level_name(action->state),
            action->urgent ? "dex_urgent_default" : "dex_hot_default"
        );
        break;
    case CLAWX_ACT_BUOY_ACK_SYNC:
        act_name = "sync_ack";
        snprintf(
            params_json,
            sizeof(params_json),
            "{\"acked\":true,\"classification\":\"%s\",\"level\":\"%s\"}",
            class_name(action->classification),
            level_name(action->state)
        );
        break;
    case CLAWX_ACT_BUOY_CLEAR:
        act_name = "clear_alert";
        snprintf(params_json, sizeof(params_json), "{\"level\":\"normal\"}");
        break;
    case CLAWX_ACT_BUOY_UNAVAILABLE:
        act_name = "display_unavailable";
        snprintf(
            params_json,
            sizeof(params_json),
            "{\"classification\":\"%s\",\"level\":\"%s\"}",
            class_name(action->classification),
            level_name(action->state)
        );
        break;
    case CLAWX_ACT_BUOY_PERSONALITY:
        act_name = "display_personality";
        if (action->personality_text[0] != '\0' && is_safe_json_token(action->personality_text)) {
            snprintf(
                params_json,
                sizeof(params_json),
                "{\"classification\":\"%s\",\"level\":\"%s\",\"mascot\":\"dex_quip\",\"text\":\"%s\"}",
                class_name(action->classification),
                level_name(action->state),
                action->personality_text
            );
        } else {
            snprintf(
                params_json,
                sizeof(params_json),
                "{\"classification\":\"%s\",\"level\":\"%s\",\"mascot\":\"dex_quip\"}",
                class_name(action->classification),
                level_name(action->state)
            );
        }
        break;
    default:
        return -1;
    }

    snprintf(
        cmd_id,
        sizeof(cmd_id),
        "cmd-ev%" PRIu32 "-rev%" PRIu32 "-%s-%s",
        action->event_id,
        wire_rev,
        buoy->peer_id,
        act_name
    );
    snprintf(
        idem_key,
        sizeof(idem_key),
        "ev%" PRIu32 "-rev%" PRIu32 "-%s-%s",
        action->event_id,
        wire_rev,
        buoy->peer_id,
        act_name
    );

    /* Strict ASCII key order for protocol/v1 canonical signing parity across C, Python, and Node. */
    n_uns = snprintf(
        unsigned_msg,
        sizeof(unsigned_msg),
        "{\"action\":\"%s\",\"auth\":{\"key_id\":\"%s\",\"scheme\":\"hmac-sha256\"},"
        "\"command_id\":\"%s\",\"event_id\":%" PRIu32 ",\"expires_mono_ms\":%" PRIu64 ","
        "\"expires_utc\":\"%s\",\"idempotency_key\":\"%s\",\"issued_mono_ms\":%" PRIu64 ","
        "\"issued_utc\":\"%s\",\"kind\":\"actuator_command\",\"locality\":\"local_lan\","
        "\"params\":%s,\"peer_id\":\"%s\",\"revision\":%" PRIu32 ",\"schema_version\":\"1.0.0\","
        "\"sent_mono_ms\":%" PRIu64 ",\"sent_utc\":\"%s\","
        "\"target_device_id\":\"%s\",\"target_entity_id\":\"%s\"}",
        act_name,
        signer->key_id,
        cmd_id,
        action->event_id,
        expires_ms,
        exp_utc_use,
        idem_key,
        now_ms,
        issued_utc,
        params_json,
        signer->peer_id,
        wire_rev,
        now_ms,
        issued_utc,
        buoy->peer_id,
        buoy->entity_id
    );
    if (n_uns <= 0 || (size_t)n_uns >= sizeof(unsigned_msg)) {
        return -1;
    }

    clawx_hmac_sha256_hex(
        (const uint8_t *)signer->secret,
        strlen(signer->secret),
        (const uint8_t *)unsigned_msg,
        (size_t)n_uns,
        mac_hex
    );

    n_out = snprintf(
        buf,
        buf_cap,
        "{\"action\":\"%s\",\"auth\":{\"key_id\":\"%s\",\"mac\":\"%s\",\"scheme\":\"hmac-sha256\"},"
        "\"command_id\":\"%s\",\"event_id\":%" PRIu32 ",\"expires_mono_ms\":%" PRIu64 ","
        "\"expires_utc\":\"%s\",\"idempotency_key\":\"%s\",\"issued_mono_ms\":%" PRIu64 ","
        "\"issued_utc\":\"%s\",\"kind\":\"actuator_command\",\"locality\":\"local_lan\","
        "\"params\":%s,\"peer_id\":\"%s\",\"revision\":%" PRIu32 ",\"schema_version\":\"1.0.0\","
        "\"sent_mono_ms\":%" PRIu64 ",\"sent_utc\":\"%s\","
        "\"target_device_id\":\"%s\",\"target_entity_id\":\"%s\"}",
        act_name,
        signer->key_id,
        mac_hex,
        cmd_id,
        action->event_id,
        expires_ms,
        exp_utc_use,
        idem_key,
        now_ms,
        issued_utc,
        params_json,
        signer->peer_id,
        wire_rev,
        now_ms,
        issued_utc,
        buoy->peer_id,
        buoy->entity_id
    );
    if (n_out <= 0 || (size_t)n_out >= buf_cap || (size_t)n_out > CLAWX_BUOY_MAX_MSG_BYTES) {
        return -1;
    }
    return n_out;
}

int clawx_buoy_format_ack(
    char *buf,
    size_t buf_cap,
    const clawx_buoy_peer_t *buoy,
    const char *ack_id,
    uint32_t event_id,
    uint32_t revision,
    const char *boot_id,
    uint32_t seq,
    uint64_t acked_mono_ms,
    const char *utc_iso
) {
    char unsigned_msg[CLAWX_BUOY_MAX_MSG_BYTES + 1];
    char mac_hex[CLAWX_SHA256_HEX_LEN + 1];
    int n_uns;
    int n_out;

    if (!buf || !buoy || !is_safe_json_token(buoy->peer_id) || !is_safe_json_token(buoy->entity_id) ||
        !is_safe_json_token(buoy->key_id) || !buoy->secret || !is_safe_json_token(ack_id) ||
        !is_safe_json_token(boot_id) || !is_safe_json_token(utc_iso)) {
        return -1;
    }

    n_uns = snprintf(
        unsigned_msg,
        sizeof(unsigned_msg),
        "{\"ack_id\":\"%s\",\"acked_mono_ms\":%" PRIu64 ",\"acked_utc\":\"%s\","
        "\"auth\":{\"key_id\":\"%s\",\"scheme\":\"hmac-sha256\"},"
        "\"boot_id\":\"%s\",\"device_id\":\"%s\",\"entity_id\":\"%s\","
        "\"event_id\":%" PRIu32 ",\"kind\":\"ack_event\",\"peer_id\":\"%s\","
        "\"revision\":%" PRIu32 ",\"schema_version\":\"1.0.0\","
        "\"sent_mono_ms\":%" PRIu64 ",\"sent_utc\":\"%s\",\"seq\":%" PRIu32 "}",
        ack_id,
        acked_mono_ms,
        utc_iso,
        buoy->key_id,
        boot_id,
        buoy->peer_id,
        buoy->entity_id,
        event_id,
        buoy->peer_id,
        revision,
        acked_mono_ms,
        utc_iso,
        seq
    );
    if (n_uns <= 0 || (size_t)n_uns >= sizeof(unsigned_msg)) {
        return -1;
    }

    clawx_hmac_sha256_hex(
        (const uint8_t *)buoy->secret,
        strlen(buoy->secret),
        (const uint8_t *)unsigned_msg,
        (size_t)n_uns,
        mac_hex
    );

    n_out = snprintf(
        buf,
        buf_cap,
        "{\"ack_id\":\"%s\",\"acked_mono_ms\":%" PRIu64 ",\"acked_utc\":\"%s\","
        "\"auth\":{\"key_id\":\"%s\",\"mac\":\"%s\",\"scheme\":\"hmac-sha256\"},"
        "\"boot_id\":\"%s\",\"device_id\":\"%s\",\"entity_id\":\"%s\","
        "\"event_id\":%" PRIu32 ",\"kind\":\"ack_event\",\"peer_id\":\"%s\","
        "\"revision\":%" PRIu32 ",\"schema_version\":\"1.0.0\","
        "\"sent_mono_ms\":%" PRIu64 ",\"sent_utc\":\"%s\",\"seq\":%" PRIu32 "}",
        ack_id,
        acked_mono_ms,
        utc_iso,
        buoy->key_id,
        mac_hex,
        boot_id,
        buoy->peer_id,
        buoy->entity_id,
        event_id,
        buoy->peer_id,
        revision,
        acked_mono_ms,
        utc_iso,
        seq
    );
    if (n_out <= 0 || (size_t)n_out >= buf_cap || (size_t)n_out > CLAWX_BUOY_MAX_MSG_BYTES) {
        return -1;
    }
    return n_out;
}

int clawx_buoy_format_receipt(
    char *buf,
    size_t buf_cap,
    const clawx_buoy_peer_t *buoy,
    const char *receipt_id,
    const char *command_id,
    uint32_t event_id,
    uint32_t revision,
    const char *stage,
    uint64_t applied_mono_ms,
    const char *utc_iso,
    const char *reason
) {
    char unsigned_msg[CLAWX_BUOY_MAX_MSG_BYTES + 1];
    char mac_hex[CLAWX_SHA256_HEX_LEN + 1];
    int n_uns;
    int n_out;

    if (!buf || !buoy || !is_safe_json_token(buoy->peer_id) || !is_safe_json_token(buoy->key_id) ||
        !buoy->secret || !is_safe_json_token(receipt_id) || !is_safe_json_token(command_id) ||
        !is_safe_json_token(stage) || !is_safe_json_token(utc_iso) || !is_safe_json_token(reason)) {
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
        buoy->key_id,
        command_id,
        buoy->peer_id,
        event_id,
        buoy->peer_id,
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
        (const uint8_t *)buoy->secret,
        strlen(buoy->secret),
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
        buoy->key_id,
        mac_hex,
        command_id,
        buoy->peer_id,
        event_id,
        buoy->peer_id,
        reason,
        receipt_id,
        revision,
        applied_mono_ms,
        utc_iso,
        stage
    );
    if (n_out <= 0 || (size_t)n_out >= buf_cap || (size_t)n_out > CLAWX_BUOY_MAX_MSG_BYTES) {
        return -1;
    }
    return n_out;
}

bool clawx_buoy_verify_cmd(
    const char *frame,
    size_t frame_len,
    const clawx_qnx_signer_t *signer,
    const char *expected_device_id,
    const char *expected_entity_id
) {
    char copy[CLAWX_BUOY_MAX_MSG_BYTES + 1];
    char version[16];
    char kind[32];
    char peer_id[64];
    char key_id[64];
    char scheme[24];
    char target_dev[64];
    char target_ent[64];
    const char *auth_obj;

    if (!frame || !signer || !signer->peer_id || !signer->key_id || !signer->secret ||
        frame_len == 0 || frame_len > CLAWX_BUOY_MAX_MSG_BYTES ||
        memchr(frame, '\0', frame_len) != NULL) {
        return false;
    }
    memcpy(copy, frame, frame_len);
    copy[frame_len] = '\0';

    auth_obj = json_find_field(copy, "auth", NULL);
    if (!auth_obj || *auth_obj != '{') {
        return false;
    }

    if (!extract_json_str_in(copy, "schema_version", version, sizeof(version)) || strcmp(version, "1.0.0") != 0 ||
        !extract_json_str_in(copy, "kind", kind, sizeof(kind)) || strcmp(kind, "actuator_command") != 0 ||
        !extract_json_str_in(copy, "peer_id", peer_id, sizeof(peer_id)) ||
        !extract_json_str_in(auth_obj, "key_id", key_id, sizeof(key_id)) ||
        !extract_json_str_in(auth_obj, "scheme", scheme, sizeof(scheme)) ||
        !extract_json_str_in(copy, "target_device_id", target_dev, sizeof(target_dev)) ||
        !extract_json_str_in(copy, "target_entity_id", target_ent, sizeof(target_ent))) {
        return false;
    }
    if (strcmp(scheme, "hmac-sha256") != 0 ||
        strcmp(peer_id, signer->peer_id) != 0 ||
        strcmp(key_id, signer->key_id) != 0) {
        return false;
    }
    if (expected_device_id && strcmp(target_dev, expected_device_id) != 0) {
        return false;
    }
    if (expected_entity_id && strcmp(target_ent, expected_entity_id) != 0) {
        return false;
    }
    return verify_canonical_hmac(copy, frame_len, signer->secret);
}

static int find_buoy_peer(const clawx_buoy_hub_t *hub, const char *peer_id, const char *key_id) {
    size_t i;
    for (i = 0; i < hub->buoy_count; ++i) {
        if (strcmp(hub->buoys[i].peer_id, peer_id) == 0 &&
            strcmp(hub->buoys[i].key_id, key_id) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static bool receipt_seen_or_record(clawx_buoy_peer_t *buoy, const char *receipt_id) {
    size_t i;
    for (i = 0; i < CLAWX_RECEIPT_RING; ++i) {
        if (buoy->seen_receipt_ids[i][0] != '\0' &&
            strcmp(buoy->seen_receipt_ids[i], receipt_id) == 0) {
            return true;
        }
    }
    snprintf(
        buoy->seen_receipt_ids[buoy->seen_receipt_next],
        sizeof(buoy->seen_receipt_ids[0]),
        "%s",
        receipt_id
    );
    buoy->seen_receipt_next = (buoy->seen_receipt_next + 1) % CLAWX_RECEIPT_RING;
    return false;
}

clawx_buoy_status_t clawx_buoy_parse_inbound(
    clawx_buoy_hub_t *hub,
    const char *frame,
    size_t frame_len,
    clawx_buoy_inbound_t *out
) {
    char copy[CLAWX_BUOY_MAX_MSG_BYTES + 1];
    char version[16];
    char kind[32];
    char peer_id[64];
    char device_id[64];
    char key_id[64];
    char scheme[24];
    char sent_utc[32];
    const char *auth_obj;
    uint64_t ev_id = 0;
    uint64_t rev = 0;
    uint64_t sent_ms = 0;
    int idx;
    clawx_buoy_peer_t *buoy;

    if (!hub || !frame || !out) {
        return CLAWX_BUOY_ERR_PARSE;
    }
    if (frame_len == 0 || frame_len > CLAWX_BUOY_MAX_MSG_BYTES) {
        return CLAWX_BUOY_ERR_SIZE;
    }
    if (memchr(frame, '\0', frame_len) != NULL) {
        return CLAWX_BUOY_ERR_PARSE;
    }

    memcpy(copy, frame, frame_len);
    copy[frame_len] = '\0';
    memset(out, 0, sizeof(*out));

    auth_obj = json_find_field(copy, "auth", NULL);
    if (!auth_obj || *auth_obj != '{') {
        return CLAWX_BUOY_ERR_PARSE;
    }

    if (!extract_json_str_in(copy, "schema_version", version, sizeof(version)) || strcmp(version, "1.0.0") != 0 ||
        !extract_json_str_in(copy, "kind", kind, sizeof(kind)) ||
        !extract_json_str_in(copy, "peer_id", peer_id, sizeof(peer_id)) ||
        !extract_json_str_in(copy, "device_id", device_id, sizeof(device_id)) ||
        !extract_json_str_in(copy, "sent_utc", sent_utc, sizeof(sent_utc)) ||
        !extract_json_u64_in(copy, "sent_mono_ms", &sent_ms) ||
        !extract_json_str_in(auth_obj, "key_id", key_id, sizeof(key_id)) ||
        !extract_json_str_in(auth_obj, "scheme", scheme, sizeof(scheme)) ||
        !extract_json_u64_in(copy, "event_id", &ev_id) || ev_id > UINT32_MAX ||
        !extract_json_u64_in(copy, "revision", &rev) || rev == 0 || rev > UINT32_MAX) {
        return CLAWX_BUOY_ERR_PARSE;
    }

    if (strcmp(scheme, "hmac-sha256") != 0 || strcmp(peer_id, device_id) != 0) {
        return CLAWX_BUOY_ERR_AUTH;
    }
    idx = find_buoy_peer(hub, peer_id, key_id);
    if (idx < 0) {
        return CLAWX_BUOY_ERR_AUTH;
    }
    buoy = &hub->buoys[(size_t)idx];

    if (!verify_canonical_hmac(copy, frame_len, buoy->secret)) {
        return CLAWX_BUOY_ERR_AUTH;
    }

    out->buoy_index = (size_t)idx;
    out->event_id = (uint32_t)ev_id;
    out->revision = (uint32_t)rev;

    if (strcmp(kind, "ack_event") == 0) {
        char entity_id[64];
        char acked_utc[32];
        uint64_t seq = 0;
        uint64_t acked_ms = 0;

        if (!extract_json_str_in(copy, "entity_id", entity_id, sizeof(entity_id)) ||
            !extract_json_str_in(copy, "ack_id", out->id, sizeof(out->id)) ||
            !extract_json_str_in(copy, "boot_id", out->boot_id, sizeof(out->boot_id)) ||
            !extract_json_str_in(copy, "acked_utc", acked_utc, sizeof(acked_utc)) ||
            !extract_json_u64_in(copy, "seq", &seq) || seq == 0 || seq > UINT32_MAX ||
            !extract_json_u64_in(copy, "acked_mono_ms", &acked_ms)) {
            return CLAWX_BUOY_ERR_PARSE;
        }
        if (strcmp(entity_id, buoy->entity_id) != 0) {
            return CLAWX_BUOY_ERR_ENTITY;
        }
        /* Reject non-increasing seq within same boot_id; allow any seq >= 1 on fresh boot_id
         * so a single dropped first UDP ACK after reboot cannot permanently lock out ACKs. */
        if (buoy->ack_seen &&
            strncmp(buoy->last_ack_boot_id, out->boot_id, CLAWX_BOOT_ID_MAX) == 0 &&
            (uint32_t)seq <= buoy->last_ack_seq) {
            return CLAWX_BUOY_ERR_REPLAY;
        }
        buoy->ack_seen = true;
        snprintf(buoy->last_ack_boot_id, sizeof(buoy->last_ack_boot_id), "%s", out->boot_id);
        buoy->last_ack_seq = (uint32_t)seq;

        out->kind = CLAWX_BUOY_MSG_ACK;
        out->seq = (uint32_t)seq;
        out->mono_ms = acked_ms;
        return CLAWX_BUOY_OK;
    }

    if (strcmp(kind, "command_receipt") == 0) {
        uint64_t applied_ms = 0;
        if (!extract_json_str_in(copy, "receipt_id", out->receipt_id, sizeof(out->receipt_id)) ||
            !extract_json_str_in(copy, "command_id", out->id, sizeof(out->id)) ||
            !extract_json_str_in(copy, "stage", out->stage, sizeof(out->stage)) ||
            !extract_json_str_in(copy, "reason", out->reason, sizeof(out->reason)) ||
            !extract_json_u64_in(copy, "applied_mono_ms", &applied_ms)) {
            return CLAWX_BUOY_ERR_PARSE;
        }
        if (strcmp(out->stage, "received") != 0 &&
            strcmp(out->stage, "applied") != 0 &&
            strcmp(out->stage, "rejected") != 0) {
            return CLAWX_BUOY_ERR_PARSE;
        }
        if (receipt_seen_or_record(buoy, out->receipt_id)) {
            return CLAWX_BUOY_ERR_REPLAY;
        }
        if (strcmp(out->stage, "applied") == 0) {
            buoy->applied_count += 1;
            buoy->last_applied_event_id = out->event_id;
            buoy->last_applied_revision = out->revision;
        }
        out->kind = CLAWX_BUOY_MSG_RECEIPT;
        out->mono_ms = applied_ms;
        return CLAWX_BUOY_OK;
    }

    return CLAWX_BUOY_ERR_PARSE;
}

static int send_udp_to(int sock_fd, const char *ip, uint16_t port, const char *buf, size_t len) {
    struct sockaddr_in dst;
    ssize_t sent;

    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(port);
    if (inet_pton(AF_INET, ip, &dst.sin_addr) != 1) {
        return -1;
    }
    sent = sendto(sock_fd, buf, len, MSG_DONTWAIT, (struct sockaddr *)&dst, sizeof(dst));
    return (sent == (ssize_t)len) ? 0 : -1;
}

int clawx_buoy_dispatch_actions(
    int sock_fd,
    clawx_buoy_hub_t *hub,
    const clawx_output_t *actions,
    uint64_t now_ms,
    const char *utc_iso
) {
    char frame[CLAWX_BUOY_MAX_MSG_BYTES + 1];
    size_t i;
    size_t b;
    int sent_total = 0;

    if (!hub || !actions || !utc_iso) {
        return -1;
    }

    for (i = 0; i < actions->count; ++i) {
        const clawx_action_t *a = &actions->items[i];
        if (!clawx_is_buoy_action(a->kind)) {
            continue;
        }
        for (b = 0; b < hub->buoy_count; ++b) {
            int n = clawx_buoy_format_cmd(
                frame,
                sizeof(frame),
                &hub->signer,
                &hub->buoys[b],
                a,
                now_ms,
                utc_iso,
                NULL
            );
            if (n <= 0) {
                return -1;
            }
            if (send_udp_to(sock_fd, hub->buoys[b].ip, hub->buoys[b].port, frame, (size_t)n) == 0) {
                hub->buoys[b].sent_count += 1;
                sent_total += 1;
            }
        }
    }
    return sent_total;
}

int clawx_buoy_poll_step(
    int sock_fd,
    int timeout_ms,
    clawx_buoy_hub_t *hub,
    clawx_engine_t *eng,
    uint64_t now_ms,
    const char *utc_iso,
    clawx_output_t *out,
    clawx_buoy_inbound_t *inbound_out,
    clawx_buoy_status_t *status_out
) {
    struct pollfd pfd;
    char pkt[CLAWX_BUOY_MAX_MSG_BYTES + 2];
    ssize_t n;
    int rc;
    clawx_buoy_inbound_t parsed;
    clawx_buoy_status_t st;

    if (!hub || !eng || !out || !utc_iso) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    if (inbound_out) {
        memset(inbound_out, 0, sizeof(*inbound_out));
    }
    if (status_out) {
        *status_out = CLAWX_BUOY_OK;
    }

    pfd.fd = sock_fd;
    pfd.events = POLLIN;
    pfd.revents = 0;

    rc = poll(&pfd, 1, timeout_ms);
    if (rc < 0) {
        return (errno == EINTR) ? 0 : -1;
    }
    if (rc == 0) {
        return 0;
    }

    n = recvfrom(sock_fd, pkt, sizeof(pkt), 0, NULL, NULL);
    if (n <= 0) {
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK || errno == ECONNREFUSED)) {
            return 0;
        }
        return -1;
    }
    if ((size_t)n > CLAWX_BUOY_MAX_MSG_BYTES) {
        if (status_out) {
            *status_out = CLAWX_BUOY_ERR_SIZE;
        }
        return 1;
    }

    st = clawx_buoy_parse_inbound(hub, pkt, (size_t)n, &parsed);
    if (status_out) {
        *status_out = st;
    }
    if (st != CLAWX_BUOY_OK) {
        return 1;
    }
    if (inbound_out) {
        *inbound_out = parsed;
    }

    if (parsed.kind == CLAWX_BUOY_MSG_ACK) {
        clawx_on_ack(eng, parsed.event_id, parsed.revision, now_ms, out);
        (void)clawx_buoy_dispatch_actions(sock_fd, hub, out, now_ms, utc_iso);
    }
    return 1;
}

bool clawx_buoy_parse_personality_cmd(
    const char *frame,
    size_t frame_len,
    const clawx_qnx_signer_t *openclaw_signer,
    clawx_personality_req_t *out
) {
    char copy[CLAWX_BUOY_MAX_MSG_BYTES + 1];
    char version[16];
    char kind[32];
    char action[32];
    char peer_id[64];
    char key_id[64];
    char scheme[24];
    char raw_text[168];
    const char *auth_obj;
    const char *params_obj;
    uint64_t ev_u64 = 0;
    uint64_t rev_u64 = 0;
    uint64_t issued_u64 = 0;
    uint64_t expires_u64 = 0;
    size_t i;
    size_t dst_i = 0;

    if (!frame || !openclaw_signer || !openclaw_signer->peer_id || !openclaw_signer->key_id ||
        !openclaw_signer->secret || openclaw_signer->secret[0] == '\0' || !out ||
        frame_len == 0 || frame_len > CLAWX_BUOY_MAX_MSG_BYTES ||
        memchr(frame, '\0', frame_len) != NULL) {
        return false;
    }

    memcpy(copy, frame, frame_len);
    copy[frame_len] = '\0';
    memset(out, 0, sizeof(*out));

    auth_obj = json_find_field(copy, "auth", NULL);
    params_obj = json_find_field(copy, "params", NULL);
    if (!auth_obj || *auth_obj != '{' || !params_obj || *params_obj != '{') {
        return false;
    }

    if (!extract_json_str_in(copy, "schema_version", version, sizeof(version)) || strcmp(version, "1.0.0") != 0 ||
        !extract_json_str_in(copy, "kind", kind, sizeof(kind)) || strcmp(kind, "actuator_command") != 0 ||
        !extract_json_str_in(copy, "action", action, sizeof(action)) || strcmp(action, "display_personality") != 0 ||
        !extract_json_str_in(copy, "peer_id", peer_id, sizeof(peer_id)) || strcmp(peer_id, openclaw_signer->peer_id) != 0 ||
        !extract_json_str_in(auth_obj, "key_id", key_id, sizeof(key_id)) || strcmp(key_id, openclaw_signer->key_id) != 0 ||
        !extract_json_str_in(auth_obj, "scheme", scheme, sizeof(scheme)) || strcmp(scheme, "hmac-sha256") != 0 ||
        !extract_json_str_in(copy, "expires_utc", out->expires_utc, sizeof(out->expires_utc)) ||
        !extract_json_u64_in(copy, "event_id", &ev_u64) || ev_u64 == 0 || ev_u64 > UINT32_MAX ||
        !extract_json_u64_in(copy, "revision", &rev_u64) || rev_u64 == 0 || rev_u64 > UINT32_MAX ||
        !extract_json_u64_in(copy, "issued_mono_ms", &issued_u64) ||
        !extract_json_u64_in(copy, "expires_mono_ms", &expires_u64) ||
        !extract_json_str_in(params_obj, "text", raw_text, sizeof(raw_text))) {
        return false;
    }

    if (!verify_canonical_hmac(copy, frame_len, openclaw_signer->secret)) {
        return false;
    }

    /* Sanitize text strictly to safe single-line printable ASCII (no quotes/backslashes/control chars). */
    for (i = 0; raw_text[i] != '\0' && dst_i < 160; ++i) {
        unsigned char c = (unsigned char)raw_text[i];
        if (c >= 0x20 && c <= 0x7e && c != '"' && c != '\\') {
            out->text[dst_i++] = (char)c;
        }
    }
    out->text[dst_i] = '\0';
    if (dst_i == 0) {
        return false;
    }

    out->event_id = (uint32_t)ev_u64;
    out->revision = (uint32_t)rev_u64;
    out->issued_mono_ms = issued_u64;
    out->expires_mono_ms = expires_u64;
    return true;
}
