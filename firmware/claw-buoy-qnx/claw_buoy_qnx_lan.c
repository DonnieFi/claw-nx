/*
 * claw_buoy_qnx_lan.c — ESP-IDF 5.4.2 Local LAN QNX Alert & ACK Bridge for Claw Buoy
 *
 * Designed to drop cleanly into /mnt/adata/opt/trap/firmware/esp-openclaw-node/examples/esp32-node/main/
 * alongside esp_openclaw_node so Claw Buoy alerts and acknowledges over local LAN even when
 * OpenClaw Gateway or WAN is disconnected.
 */

#include "claw_buoy_qnx_lan.h"

#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cJSON.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "mbedtls/md.h"

#define CLAW_QNX_MAX_MSG_BYTES 2048
#define CLAW_QNX_SHA256_HEX    64
#define CLAW_QNX_IDEM_RING     16

static const char *TAG = "claw_buoy_qnx";

static claw_buoy_qnx_config_t s_cfg;
static SemaphoreHandle_t s_lock;
static SemaphoreHandle_t s_tx_lock;
static char s_tx_uns[CLAW_QNX_MAX_MSG_BYTES + 1];
static char s_tx_out[CLAW_QNX_MAX_MSG_BYTES + 1];
static char s_idem_keys[CLAW_QNX_IDEM_RING][128];
static size_t s_idem_next = 0;
static int s_sock = -1;
static char s_boot_id[32];
static uint32_t s_ack_seq = 0;
static uint32_t s_obs_seq = 0;
static uint32_t s_rcpt_seq = 0;
static claw_buoy_qnx_state_t s_state;
static bool s_started = false;

static uint64_t mono_now_ms(void) {
    return (uint64_t)(esp_timer_get_time() / 1000LL);
}

static void format_utc_iso(char *buf, size_t cap, uint64_t mono_ms) {
    time_t now = time(NULL);
    time_t t = (now > 1700000000) ? now : (time_t)(mono_ms / 1000ULL);
    struct tm tm_utc;
    if (gmtime_r(&t, &tm_utc) != NULL && strftime(buf, cap, "%Y-%m-%dT%H:%M:%SZ", &tm_utc) > 0) {
        return;
    }
    snprintf(buf, cap, "1970-01-01T00:00:00Z");
}

static bool is_lower_hex(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}

static bool ct_eq_hex(const char *a, const char *b, size_t n) {
    uint8_t diff = 0;
    for (size_t i = 0; i < n; ++i) {
        diff |= (uint8_t)((unsigned char)a[i] ^ (unsigned char)b[i]);
    }
    return diff == 0;
}

static bool json_escape_str(const char *src, char *dst, size_t dst_cap) {
    size_t i = 0;
    if (!src || !dst || dst_cap == 0) {
        return false;
    }
    while (*src != '\0') {
        unsigned char c = (unsigned char)*src++;
        if (c < 0x20) {
            return false;
        }
        if (c == '"' || c == '\\') {
            if (i + 2 >= dst_cap) {
                return false;
            }
            dst[i++] = '\\';
            dst[i++] = (char)c;
        } else {
            if (i + 1 >= dst_cap) {
                return false;
            }
            dst[i++] = (char)c;
        }
    }
    dst[i] = '\0';
    return true;
}

static bool json_u64_strict(const cJSON *item, uint64_t min_v, uint64_t max_v, uint64_t *out) {
    if (!cJSON_IsNumber(item) || !isfinite(item->valuedouble) ||
        item->valuedouble < 0.0 || floor(item->valuedouble) != item->valuedouble ||
        item->valuedouble > 9007199254740991.0) {
        return false;
    }
    uint64_t v = (uint64_t)item->valuedouble;
    if (v < min_v || v > max_v) {
        return false;
    }
    *out = v;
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

static bool hmac_sha256_hex(const char *secret, const char *msg, size_t len, char hex_out[65]) {
    static const char HEX[] = "0123456789abcdef";
    uint8_t digest[32];
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!md || !secret || !msg) {
        return false;
    }
    if (mbedtls_md_hmac(
            md,
            (const unsigned char *)secret,
            strlen(secret),
            (const unsigned char *)msg,
            len,
            digest) != 0) {
        return false;
    }
    for (size_t i = 0; i < 32; ++i) {
        hex_out[i * 2] = HEX[(digest[i] >> 4) & 0x0f];
        hex_out[i * 2 + 1] = HEX[digest[i] & 0x0f];
    }
    hex_out[64] = '\0';
    return true;
}

/* Copies into NUL-terminated static buffer (single-threaded qnx_lan_task), strips auth.mac, verifies HMAC. */
static bool verify_canonical_frame(const char *frame, size_t len, const char *secret) {
    static char copy_buf[CLAW_QNX_MAX_MSG_BYTES + 1];
    static char signing_buf[CLAW_QNX_MAX_MSG_BYTES + 1];
    char expected_hex[65];
    const char *auth_obj;
    const char *mac_key_start = NULL;
    const char *mac_val;
    const char *mac_hex;
    const char *remove_start;
    const char *remove_end;
    size_t prefix_len;
    size_t suffix_off;
    size_t suffix_len;

    if (!frame || !secret || len == 0 || len > CLAW_QNX_MAX_MSG_BYTES || memchr(frame, '\0', len) != NULL) {
        return false;
    }
    memcpy(copy_buf, frame, len);
    copy_buf[len] = '\0';

    auth_obj = json_find_field(copy_buf, "auth", NULL);
    if (!auth_obj || *auth_obj != '{') {
        return false;
    }
    mac_val = json_find_field(auth_obj, "mac", &mac_key_start);
    if (!mac_val || !mac_key_start || *mac_val != '"') {
        return false;
    }
    mac_hex = mac_val + 1;
    if ((size_t)(mac_hex - copy_buf) + CLAW_QNX_SHA256_HEX + 1 > len ||
        mac_hex[CLAW_QNX_SHA256_HEX] != '"') {
        return false;
    }
    for (size_t i = 0; i < CLAW_QNX_SHA256_HEX; ++i) {
        if (!is_lower_hex(mac_hex[i])) {
            return false;
        }
    }

    remove_start = mac_key_start;
    remove_end = mac_hex + CLAW_QNX_SHA256_HEX + 1;
    if (remove_start > auth_obj && remove_start[-1] == ',') {
        remove_start--;
    } else if (*remove_end == ',') {
        remove_end++;
    } else {
        return false;
    }

    prefix_len = (size_t)(remove_start - copy_buf);
    suffix_off = (size_t)(remove_end - copy_buf);
    suffix_len = len - suffix_off;
    memcpy(signing_buf, copy_buf, prefix_len);
    memcpy(signing_buf + prefix_len, copy_buf + suffix_off, suffix_len);
    signing_buf[prefix_len + suffix_len] = '\0';

    if (!hmac_sha256_hex(secret, signing_buf, prefix_len + suffix_len, expected_hex)) {
        return false;
    }
    return ct_eq_hex(mac_hex, expected_hex, CLAW_QNX_SHA256_HEX);
}

static bool idem_seen_or_record(const char *idem_key) {
    for (size_t i = 0; i < CLAW_QNX_IDEM_RING; ++i) {
        if (s_idem_keys[i][0] != '\0' && strcmp(s_idem_keys[i], idem_key) == 0) {
            return true;
        }
    }
    snprintf(s_idem_keys[s_idem_next], sizeof(s_idem_keys[0]), "%s", idem_key);
    s_idem_next = (s_idem_next + 1) % CLAW_QNX_IDEM_RING;
    return false;
}

static esp_err_t send_udp_qnx(uint16_t port, const char *buf, size_t len) {
    struct sockaddr_in dst;
    if (s_sock < 0 || !s_cfg.qnx_ip || port == 0) {
        return ESP_ERR_INVALID_STATE;
    }
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(port);
    if (inet_pton(AF_INET, s_cfg.qnx_ip, &dst.sin_addr) != 1) {
        return ESP_ERR_INVALID_ARG;
    }
    int sent = sendto(s_sock, buf, len, 0, (struct sockaddr *)&dst, sizeof(dst));
    return (sent == (int)len) ? ESP_OK : ESP_FAIL;
}

static void send_receipt(const char *cmd_id, uint32_t event_id, uint32_t rev, const char *stage, const char *reason) {
    char esc_cmd[160];
    char esc_reason[96];
    char mac[65];
    char utc[32];
    char rcpt_id[48];
    uint64_t now_ms = mono_now_ms();
    uint32_t wire_rev = (rev > 0) ? rev : 1U;

    if (!json_escape_str(cmd_id, esc_cmd, sizeof(esc_cmd)) ||
        !json_escape_str(reason, esc_reason, sizeof(esc_reason))) {
        return;
    }

    xSemaphoreTake(s_tx_lock, portMAX_DELAY);
    format_utc_iso(utc, sizeof(utc), now_ms);
    snprintf(rcpt_id, sizeof(rcpt_id), "rcpt-ev%" PRIu32 "-rev%" PRIu32 "-%" PRIu32, event_id, wire_rev, ++s_rcpt_seq);

    int n_uns = snprintf(
        s_tx_uns,
        sizeof(s_tx_uns),
        "{\"applied_mono_ms\":%" PRIu64 ",\"auth\":{\"key_id\":\"%s\",\"scheme\":\"hmac-sha256\"},"
        "\"command_id\":\"%s\",\"device_id\":\"%s\",\"event_id\":%" PRIu32 ","
        "\"kind\":\"command_receipt\",\"peer_id\":\"%s\",\"reason\":\"%s\","
        "\"receipt_id\":\"%s\",\"revision\":%" PRIu32 ",\"schema_version\":\"1.0.0\","
        "\"sent_mono_ms\":%" PRIu64 ",\"sent_utc\":\"%s\",\"stage\":\"%s\"}",
        now_ms,
        s_cfg.buoy_key_id,
        esc_cmd,
        s_cfg.buoy_peer_id,
        event_id,
        s_cfg.buoy_peer_id,
        esc_reason,
        rcpt_id,
        wire_rev,
        now_ms,
        utc,
        stage
    );
    if (n_uns <= 0 || (size_t)n_uns >= sizeof(s_tx_uns) ||
        !hmac_sha256_hex(s_cfg.buoy_hmac_secret, s_tx_uns, (size_t)n_uns, mac)) {
        xSemaphoreGive(s_tx_lock);
        return;
    }

    int n_out = snprintf(
        s_tx_out,
        sizeof(s_tx_out),
        "{\"applied_mono_ms\":%" PRIu64 ",\"auth\":{\"key_id\":\"%s\",\"mac\":\"%s\",\"scheme\":\"hmac-sha256\"},"
        "\"command_id\":\"%s\",\"device_id\":\"%s\",\"event_id\":%" PRIu32 ","
        "\"kind\":\"command_receipt\",\"peer_id\":\"%s\",\"reason\":\"%s\","
        "\"receipt_id\":\"%s\",\"revision\":%" PRIu32 ",\"schema_version\":\"1.0.0\","
        "\"sent_mono_ms\":%" PRIu64 ",\"sent_utc\":\"%s\",\"stage\":\"%s\"}",
        now_ms,
        s_cfg.buoy_key_id,
        mac,
        esc_cmd,
        s_cfg.buoy_peer_id,
        event_id,
        s_cfg.buoy_peer_id,
        esc_reason,
        rcpt_id,
        wire_rev,
        now_ms,
        utc,
        stage
    );
    if (n_out > 0 && n_out <= CLAW_QNX_MAX_MSG_BYTES) {
        (void)send_udp_qnx(s_cfg.qnx_buoy_port, s_tx_out, (size_t)n_out);
    }
    xSemaphoreGive(s_tx_lock);
}

static void handle_qnx_packet(const char *pkt, size_t len) {
    if (!verify_canonical_frame(pkt, len, s_cfg.qnx_hmac_secret)) {
        ESP_LOGW(TAG, "rejected QNX packet: HMAC verification failed");
        return;
    }

    cJSON *root = cJSON_ParseWithLength(pkt, len);
    if (!root) {
        return;
    }

    const cJSON *ver = cJSON_GetObjectItemCaseSensitive(root, "schema_version");
    const cJSON *auth = cJSON_GetObjectItemCaseSensitive(root, "auth");
    const cJSON *key_id = cJSON_IsObject(auth) ? cJSON_GetObjectItemCaseSensitive(auth, "key_id") : NULL;
    const cJSON *scheme = cJSON_IsObject(auth) ? cJSON_GetObjectItemCaseSensitive(auth, "scheme") : NULL;
    const cJSON *kind = cJSON_GetObjectItemCaseSensitive(root, "kind");
    const cJSON *peer = cJSON_GetObjectItemCaseSensitive(root, "peer_id");
    const cJSON *tdev = cJSON_GetObjectItemCaseSensitive(root, "target_device_id");
    const cJSON *tent = cJSON_GetObjectItemCaseSensitive(root, "target_entity_id");
    const cJSON *act = cJSON_GetObjectItemCaseSensitive(root, "action");
    const cJSON *cid = cJSON_GetObjectItemCaseSensitive(root, "command_id");
    const cJSON *idem = cJSON_GetObjectItemCaseSensitive(root, "idempotency_key");
    const cJSON *ev = cJSON_GetObjectItemCaseSensitive(root, "event_id");
    const cJSON *rev = cJSON_GetObjectItemCaseSensitive(root, "revision");
    const cJSON *issued = cJSON_GetObjectItemCaseSensitive(root, "issued_mono_ms");
    const cJSON *expires = cJSON_GetObjectItemCaseSensitive(root, "expires_mono_ms");
    const cJSON *expires_utc = cJSON_GetObjectItemCaseSensitive(root, "expires_utc");
    const cJSON *issued_utc = cJSON_GetObjectItemCaseSensitive(root, "issued_utc");
    const cJSON *params = cJSON_GetObjectItemCaseSensitive(root, "params");

    uint64_t ev_u64 = 0;
    uint64_t rev_u64 = 0;
    uint64_t issued_ms = 0;
    uint64_t expires_ms = 0;

    if (!cJSON_IsString(ver) || strcmp(ver->valuestring, "1.0.0") != 0 ||
        !cJSON_IsString(key_id) || strcmp(key_id->valuestring, s_cfg.qnx_key_id) != 0 ||
        !cJSON_IsString(scheme) || strcmp(scheme->valuestring, "hmac-sha256") != 0 ||
        !cJSON_IsString(kind) || strcmp(kind->valuestring, "actuator_command") != 0 ||
        !cJSON_IsString(peer) || strcmp(peer->valuestring, s_cfg.qnx_peer_id) != 0 ||
        !cJSON_IsString(tdev) || strcmp(tdev->valuestring, s_cfg.buoy_peer_id) != 0 ||
        !cJSON_IsString(tent) || strcmp(tent->valuestring, s_cfg.buoy_entity_id) != 0 ||
        !cJSON_IsString(act) || !cJSON_IsString(cid) || cid->valuestring[0] == '\0' ||
        !cJSON_IsString(idem) || idem->valuestring[0] == '\0' ||
        !cJSON_IsString(issued_utc) || issued_utc->valuestring[0] == '\0' ||
        !json_u64_strict(ev, 0, UINT32_MAX, &ev_u64) ||
        !json_u64_strict(rev, 1, UINT32_MAX, &rev_u64) ||
        !json_u64_strict(issued, 0, UINT64_MAX, &issued_ms) ||
        !json_u64_strict(expires, 1, UINT64_MAX, &expires_ms)) {
        cJSON_Delete(root);
        return;
    }

    uint32_t event_id = (uint32_t)ev_u64;
    uint32_t revision = (uint32_t)rev_u64;

    if (expires_ms <= issued_ms || !cJSON_IsString(expires_utc) ||
        strlen(expires_utc->valuestring) != 20 || strlen(issued_utc->valuestring) != 20 ||
        strcmp(expires_utc->valuestring, issued_utc->valuestring) <= 0) {
        send_receipt(cid->valuestring, event_id, revision, "rejected", "invalid_expiry_window");
        cJSON_Delete(root);
        return;
    }

    claw_buoy_qnx_action_t mapped = CLAW_BUOY_QNX_ACT_NONE;
    if (strcmp(act->valuestring, "display_alert") == 0) {
        mapped = CLAW_BUOY_QNX_ACT_DISPLAY_ALERT;
    } else if (strcmp(act->valuestring, "sync_ack") == 0) {
        mapped = CLAW_BUOY_QNX_ACT_SYNC_ACK;
    } else if (strcmp(act->valuestring, "clear_alert") == 0) {
        mapped = CLAW_BUOY_QNX_ACT_CLEAR_ALERT;
    } else if (strcmp(act->valuestring, "display_unavailable") == 0) {
        mapped = CLAW_BUOY_QNX_ACT_DISPLAY_UNAVAILABLE;
    } else if (strcmp(act->valuestring, "display_personality") == 0) {
        mapped = CLAW_BUOY_QNX_ACT_DISPLAY_PERSONALITY;
    } else {
        send_receipt(cid->valuestring, event_id, revision, "rejected", "unsupported_action");
        cJSON_Delete(root);
        return;
    }

    claw_buoy_qnx_state_t next_state;
    bool stale = false;
    bool duplicate = false;
    uint64_t local_now_ms = mono_now_ms();

    /* Sender monotonic values only compare within one uptime. Use UTC for
     * absolute expiry once the board has a wall clock, never a silence heuristic. */
    if (time(NULL) > 1700000000) {
        char now_utc[32];
        format_utc_iso(now_utc, sizeof(now_utc), local_now_ms);
        if (strcmp(now_utc, expires_utc->valuestring) >= 0) {
            send_receipt(cid->valuestring, event_id, revision, "rejected", "expired");
            cJSON_Delete(root);
            return;
        }
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool qnx_rebooted = event_id <= 1 && revision == 1 &&
                        issued_ms < s_state.last_issued_mono_ms &&
                        strcmp(issued_utc->valuestring, s_state.last_issued_utc) > 0;
    if (qnx_rebooted) {
        memset(s_idem_keys, 0, sizeof(s_idem_keys));
        s_idem_next = 0;
    }

    bool idle_state_change = (event_id == 0 && s_state.event_id == 0 &&
                              mapped != s_state.action &&
                              issued_ms > s_state.last_issued_mono_ms);
    bool restore_from_unavail = (s_state.action == CLAW_BUOY_QNX_ACT_DISPLAY_UNAVAILABLE &&
                                 mapped == CLAW_BUOY_QNX_ACT_DISPLAY_ALERT &&
                                 event_id == s_state.event_id &&
                                 revision >= s_state.revision &&
                                 issued_ms >= s_state.last_issued_mono_ms);

    if (!qnx_rebooted &&
               (event_id < s_state.event_id ||
                (event_id == s_state.event_id && revision < s_state.revision) ||
                (event_id == s_state.event_id && revision == s_state.revision &&
                 s_state.last_issued_mono_ms > 0 && issued_ms < s_state.last_issued_mono_ms))) {
        stale = true;
    } else if (!idle_state_change && !restore_from_unavail && idem_seen_or_record(idem->valuestring)) {
        duplicate = true;
    } else {
        bool same_event = (!qnx_rebooted && event_id == s_state.event_id);
        memset(&next_state, 0, sizeof(next_state));
        next_state.action = mapped;
        next_state.event_id = event_id;
        next_state.revision = revision;
        next_state.last_issued_mono_ms = issued_ms;
        next_state.last_rx_local_mono_ms = local_now_ms;
        snprintf(next_state.last_issued_utc, sizeof(next_state.last_issued_utc), "%s", issued_utc->valuestring);

        /* Preserve acked across same-event refreshes (unavailable/personality); clear on clear_alert or new event. */
        if (mapped == CLAW_BUOY_QNX_ACT_CLEAR_ALERT) {
            next_state.acked = false;
        } else if (mapped == CLAW_BUOY_QNX_ACT_SYNC_ACK) {
            next_state.acked = true;
        } else if (same_event) {
            next_state.acked = s_state.acked;
        }

        /* Translate relative QNX countdown window onto ESP32 local monotonic clock domain. */
        uint64_t rel_ms = expires_ms - issued_ms;
        if (cJSON_IsObject(params)) {
            const cJSON *lvl = cJSON_GetObjectItemCaseSensitive(params, "level");
            const cJSON *cls = cJSON_GetObjectItemCaseSensitive(params, "classification");
            const cJSON *mas = cJSON_GetObjectItemCaseSensitive(params, "mascot");
            const cJSON *txt = cJSON_GetObjectItemCaseSensitive(params, "text");
            const cJSON *dl = cJSON_GetObjectItemCaseSensitive(params, "ack_deadline_mono_ms");
            uint64_t dl_u64 = 0;
            if (cJSON_IsString(lvl)) {
                snprintf(next_state.level, sizeof(next_state.level), "%s", lvl->valuestring);
            }
            if (cJSON_IsString(cls)) {
                snprintf(next_state.classification, sizeof(next_state.classification), "%s", cls->valuestring);
            }
            if (cJSON_IsString(mas)) {
                snprintf(next_state.mascot, sizeof(next_state.mascot), "%s", mas->valuestring);
            }
            if (cJSON_IsString(txt)) {
                size_t ti = 0;
                const char *src = txt->valuestring;
                while (*src != '\0' && ti < 160 && ti + 1 < sizeof(next_state.text)) {
                    unsigned char ch = (unsigned char)*src++;
                    next_state.text[ti++] = (ch >= 0x20 && ch <= 0x7e) ? (char)ch : ' ';
                }
                next_state.text[ti] = '\0';
            }
            if (json_u64_strict(dl, 1, UINT64_MAX, &dl_u64) && dl_u64 > issued_ms) {
                rel_ms = dl_u64 - issued_ms;
            }
        }
        if (mapped == CLAW_BUOY_QNX_ACT_DISPLAY_ALERT && !next_state.acked) {
            next_state.ack_remaining_ms = rel_ms;
            next_state.local_ack_deadline_mono_ms = local_now_ms + rel_ms;
        } else if (mapped == CLAW_BUOY_QNX_ACT_DISPLAY_PERSONALITY && same_event && !next_state.acked) {
            next_state.ack_remaining_ms = s_state.ack_remaining_ms;
            next_state.local_ack_deadline_mono_ms = s_state.local_ack_deadline_mono_ms;
        }
        s_state = next_state;
    }
    xSemaphoreGive(s_lock);

    if (duplicate) {
        send_receipt(cid->valuestring, event_id, revision, "applied", "duplicate_idempotent");
        cJSON_Delete(root);
        return;
    }
    if (stale) {
        send_receipt(cid->valuestring, event_id, revision, "rejected", "stale_revision");
        cJSON_Delete(root);
        return;
    }

    if (s_cfg.on_alert) {
        s_cfg.on_alert(&next_state, s_cfg.user_ctx);
    }
    send_receipt(cid->valuestring, event_id, revision, "applied", act->valuestring);
    cJSON_Delete(root);
}

static void qnx_lan_task(void *arg) {
    (void)arg;
    static char rx_buf[CLAW_QNX_MAX_MSG_BYTES + 2];

    while (1) {
        int n = recvfrom(s_sock, rx_buf, sizeof(rx_buf), 0, NULL, NULL);
        if (n <= 0) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        if (n > CLAW_QNX_MAX_MSG_BYTES) {
            ESP_LOGW(TAG, "dropped oversized QNX packet (%d bytes)", n);
            continue;
        }
        rx_buf[n] = '\0';
        handle_qnx_packet(rx_buf, (size_t)n);
    }
}

esp_err_t claw_buoy_qnx_lan_start(const claw_buoy_qnx_config_t *cfg) {
    if (!cfg || !cfg->qnx_ip || !cfg->qnx_peer_id || !cfg->qnx_key_id || !cfg->qnx_hmac_secret ||
        !cfg->buoy_peer_id || !cfg->buoy_entity_id || !cfg->buoy_key_id || !cfg->buoy_hmac_secret) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_started) {
        return ESP_OK;
    }

    s_cfg = *cfg;
    if (s_cfg.qnx_buoy_port == 0) {
        s_cfg.qnx_buoy_port = 41235;
    }
    if (s_cfg.qnx_ingress_port == 0) {
        s_cfg.qnx_ingress_port = 41234;
    }
    if (s_cfg.listen_port == 0) {
        s_cfg.listen_port = 41236;
    }

    s_lock = xSemaphoreCreateMutex();
    s_tx_lock = xSemaphoreCreateMutex();
    if (!s_lock || !s_tx_lock) {
        if (s_lock) {
            vSemaphoreDelete(s_lock);
            s_lock = NULL;
        }
        if (s_tx_lock) {
            vSemaphoreDelete(s_tx_lock);
            s_tx_lock = NULL;
        }
        return ESP_ERR_NO_MEM;
    }
    memset(&s_state, 0, sizeof(s_state));
    memset(s_idem_keys, 0, sizeof(s_idem_keys));
    s_idem_next = 0;
    snprintf(s_boot_id, sizeof(s_boot_id), "buoy-%08" PRIx32, (uint32_t)esp_random());

    s_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (s_sock < 0) {
        vSemaphoreDelete(s_lock);
        vSemaphoreDelete(s_tx_lock);
        s_lock = NULL;
        s_tx_lock = NULL;
        return ESP_FAIL;
    }
    struct sockaddr_in bind_addr;
    memset(&bind_addr, 0, sizeof(bind_addr));
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    bind_addr.sin_port = htons(s_cfg.listen_port);
    if (bind(s_sock, (struct sockaddr *)&bind_addr, sizeof(bind_addr)) != 0) {
        close(s_sock);
        s_sock = -1;
        vSemaphoreDelete(s_lock);
        vSemaphoreDelete(s_tx_lock);
        s_lock = NULL;
        s_tx_lock = NULL;
        return ESP_FAIL;
    }

    BaseType_t ok = xTaskCreate(qnx_lan_task, "qnx_lan_buoy", 6144, NULL, 5, NULL);
    if (ok != pdPASS) {
        close(s_sock);
        s_sock = -1;
        vSemaphoreDelete(s_lock);
        vSemaphoreDelete(s_tx_lock);
        s_lock = NULL;
        s_tx_lock = NULL;
        return ESP_ERR_NO_MEM;
    }

    s_started = true;
    ESP_LOGI(TAG, "QNX LAN bridge listening on UDP %u (boot_id=%s)", (unsigned)s_cfg.listen_port, s_boot_id);
    return ESP_OK;
}

esp_err_t claw_buoy_qnx_send_ack(void) {
    char mac[65];
    char utc[32];
    char ack_id[48];
    uint32_t ev_id;
    uint32_t rev;
    uint32_t seq;
    bool can_ack;
    uint64_t now_ms = mono_now_ms();
    esp_err_t res = ESP_FAIL;

    if (!s_started) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);
    ev_id = s_state.event_id;
    rev = s_state.revision;
    can_ack = (ev_id > 0 && rev > 0 && !s_state.acked &&
               s_state.action != CLAW_BUOY_QNX_ACT_NONE &&
               s_state.action != CLAW_BUOY_QNX_ACT_CLEAR_ALERT);
    xSemaphoreGive(s_lock);

    if (!can_ack) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_tx_lock, portMAX_DELAY);
    seq = ++s_ack_seq;
    format_utc_iso(utc, sizeof(utc), now_ms);
    snprintf(ack_id, sizeof(ack_id), "ack-ev%" PRIu32 "-%" PRIu32, ev_id, seq);

    int n_uns = snprintf(
        s_tx_uns,
        sizeof(s_tx_uns),
        "{\"ack_id\":\"%s\",\"acked_mono_ms\":%" PRIu64 ",\"acked_utc\":\"%s\","
        "\"auth\":{\"key_id\":\"%s\",\"scheme\":\"hmac-sha256\"},"
        "\"boot_id\":\"%s\",\"device_id\":\"%s\",\"entity_id\":\"%s\","
        "\"event_id\":%" PRIu32 ",\"kind\":\"ack_event\",\"peer_id\":\"%s\","
        "\"revision\":%" PRIu32 ",\"schema_version\":\"1.0.0\","
        "\"sent_mono_ms\":%" PRIu64 ",\"sent_utc\":\"%s\",\"seq\":%" PRIu32 "}",
        ack_id,
        now_ms,
        utc,
        s_cfg.buoy_key_id,
        s_boot_id,
        s_cfg.buoy_peer_id,
        s_cfg.buoy_entity_id,
        ev_id,
        s_cfg.buoy_peer_id,
        rev,
        now_ms,
        utc,
        seq
    );
    if (n_uns > 0 && (size_t)n_uns < sizeof(s_tx_uns) &&
        hmac_sha256_hex(s_cfg.buoy_hmac_secret, s_tx_uns, (size_t)n_uns, mac)) {
        int n_out = snprintf(
            s_tx_out,
            sizeof(s_tx_out),
            "{\"ack_id\":\"%s\",\"acked_mono_ms\":%" PRIu64 ",\"acked_utc\":\"%s\","
            "\"auth\":{\"key_id\":\"%s\",\"mac\":\"%s\",\"scheme\":\"hmac-sha256\"},"
            "\"boot_id\":\"%s\",\"device_id\":\"%s\",\"entity_id\":\"%s\","
            "\"event_id\":%" PRIu32 ",\"kind\":\"ack_event\",\"peer_id\":\"%s\","
            "\"revision\":%" PRIu32 ",\"schema_version\":\"1.0.0\","
            "\"sent_mono_ms\":%" PRIu64 ",\"sent_utc\":\"%s\",\"seq\":%" PRIu32 "}",
            ack_id,
            now_ms,
            utc,
            s_cfg.buoy_key_id,
            mac,
            s_boot_id,
            s_cfg.buoy_peer_id,
            s_cfg.buoy_entity_id,
            ev_id,
            s_cfg.buoy_peer_id,
            rev,
            now_ms,
            utc,
            seq
        );
        if (n_out > 0 && n_out <= CLAW_QNX_MAX_MSG_BYTES) {
            res = send_udp_qnx(s_cfg.qnx_buoy_port, s_tx_out, (size_t)n_out);
        }
    }
    xSemaphoreGive(s_tx_lock);
    return res;
}

bool claw_buoy_qnx_get_state(claw_buoy_qnx_state_t *out) {
    if (!s_started || !out) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_state;
    xSemaphoreGive(s_lock);
    return true;
}

esp_err_t claw_buoy_qnx_send_aht20(double temp_c, double humidity_pct, bool ok) {
    char mac[65];
    char utc[32];
    char t_str[16];
    char h_str[16];
    uint64_t now_ms = mono_now_ms();
    uint32_t seq;
    int n_uns;
    int n_out;
    esp_err_t res = ESP_FAIL;

    if (!s_started) {
        return ESP_ERR_INVALID_STATE;
    }

    /* Hold s_tx_lock across seq selection and UDP send so concurrent callers preserve wire seq order. */
    xSemaphoreTake(s_tx_lock, portMAX_DELAY);
    seq = s_obs_seq + 1;
    format_utc_iso(utc, sizeof(utc), now_ms);
    if (ok && isfinite(temp_c) && isfinite(humidity_pct)) {
        long t10 = lround(temp_c * 10.0);
        long h10 = lround(humidity_pct * 10.0);
        if ((labs(t10) % 10) == 0) {
            snprintf(t_str, sizeof(t_str), "%ld", t10 / 10);
        } else {
            snprintf(t_str, sizeof(t_str), "%s%ld.%ld", t10 < 0 ? "-" : "", labs(t10) / 10, labs(t10) % 10);
        }
        if ((labs(h10) % 10) == 0) {
            snprintf(h_str, sizeof(h_str), "%ld", h10 / 10);
        } else {
            snprintf(h_str, sizeof(h_str), "%s%ld.%ld", h10 < 0 ? "-" : "", labs(h10) / 10, labs(h10) % 10);
        }
        n_uns = snprintf(
            s_tx_uns,
            sizeof(s_tx_uns),
            "{\"auth\":{\"key_id\":\"%s\",\"scheme\":\"hmac-sha256\"},"
            "\"boot_id\":\"%s\",\"device_id\":\"%s\",\"entity_id\":\"%s\","
            "\"freshness_ttl_ms\":45000,\"kind\":\"sensor_observation\","
            "\"locality\":\"local_lan\",\"location_scope\":\"indoor\","
            "\"observed_mono_ms\":%" PRIu64 ",\"observed_utc\":\"%s\","
            "\"peer_id\":\"%s\",\"quality\":\"ok\","
            "\"readings\":{\"humidity_pct\":%s,\"temp_c\":%s},"
            "\"schema_version\":\"1.0.0\",\"sent_mono_ms\":%" PRIu64 ","
            "\"sent_utc\":\"%s\",\"seq\":%" PRIu32 ","
            "\"units\":{\"humidity_pct\":\"%%RH\",\"temp_c\":\"degC\"}}",
            s_cfg.buoy_key_id, s_boot_id, s_cfg.buoy_peer_id, s_cfg.buoy_entity_id,
            now_ms, utc, s_cfg.buoy_peer_id, h_str, t_str, now_ms, utc, seq
        );
    } else {
        n_uns = snprintf(
            s_tx_uns,
            sizeof(s_tx_uns),
            "{\"auth\":{\"key_id\":\"%s\",\"scheme\":\"hmac-sha256\"},"
            "\"boot_id\":\"%s\",\"device_id\":\"%s\",\"entity_id\":\"%s\","
            "\"freshness_ttl_ms\":45000,\"kind\":\"sensor_observation\","
            "\"locality\":\"local_lan\",\"location_scope\":\"indoor\","
            "\"observed_mono_ms\":%" PRIu64 ",\"observed_utc\":\"%s\","
            "\"peer_id\":\"%s\",\"quality\":\"unavailable\","
            "\"readings\":{},\"schema_version\":\"1.0.0\","
            "\"sent_mono_ms\":%" PRIu64 ",\"sent_utc\":\"%s\",\"seq\":%" PRIu32 ",\"units\":{}}",
            s_cfg.buoy_key_id, s_boot_id, s_cfg.buoy_peer_id, s_cfg.buoy_entity_id,
            now_ms, utc, s_cfg.buoy_peer_id, now_ms, utc, seq
        );
    }
    if (n_uns > 0 && (size_t)n_uns < sizeof(s_tx_uns) &&
        hmac_sha256_hex(s_cfg.buoy_hmac_secret, s_tx_uns, (size_t)n_uns, mac)) {
        if (ok && isfinite(temp_c) && isfinite(humidity_pct)) {
            n_out = snprintf(
                s_tx_out,
                sizeof(s_tx_out),
                "{\"auth\":{\"key_id\":\"%s\",\"mac\":\"%s\",\"scheme\":\"hmac-sha256\"},"
                "\"boot_id\":\"%s\",\"device_id\":\"%s\",\"entity_id\":\"%s\","
                "\"freshness_ttl_ms\":45000,\"kind\":\"sensor_observation\","
                "\"locality\":\"local_lan\",\"location_scope\":\"indoor\","
                "\"observed_mono_ms\":%" PRIu64 ",\"observed_utc\":\"%s\","
                "\"peer_id\":\"%s\",\"quality\":\"ok\","
                "\"readings\":{\"humidity_pct\":%s,\"temp_c\":%s},"
                "\"schema_version\":\"1.0.0\",\"sent_mono_ms\":%" PRIu64 ","
                "\"sent_utc\":\"%s\",\"seq\":%" PRIu32 ","
                "\"units\":{\"humidity_pct\":\"%%RH\",\"temp_c\":\"degC\"}}",
                s_cfg.buoy_key_id, mac, s_boot_id, s_cfg.buoy_peer_id, s_cfg.buoy_entity_id,
                now_ms, utc, s_cfg.buoy_peer_id, h_str, t_str, now_ms, utc, seq
            );
        } else {
            n_out = snprintf(
                s_tx_out,
                sizeof(s_tx_out),
                "{\"auth\":{\"key_id\":\"%s\",\"mac\":\"%s\",\"scheme\":\"hmac-sha256\"},"
                "\"boot_id\":\"%s\",\"device_id\":\"%s\",\"entity_id\":\"%s\","
                "\"freshness_ttl_ms\":45000,\"kind\":\"sensor_observation\","
                "\"locality\":\"local_lan\",\"location_scope\":\"indoor\","
                "\"observed_mono_ms\":%" PRIu64 ",\"observed_utc\":\"%s\","
                "\"peer_id\":\"%s\",\"quality\":\"unavailable\","
                "\"readings\":{},\"schema_version\":\"1.0.0\","
                "\"sent_mono_ms\":%" PRIu64 ",\"sent_utc\":\"%s\",\"seq\":%" PRIu32 ",\"units\":{}}",
                s_cfg.buoy_key_id, mac, s_boot_id, s_cfg.buoy_peer_id, s_cfg.buoy_entity_id,
                now_ms, utc, s_cfg.buoy_peer_id, now_ms, utc, seq
            );
        }
        if (n_out > 0 && n_out <= CLAW_QNX_MAX_MSG_BYTES) {
            res = send_udp_qnx(s_cfg.qnx_ingress_port, s_tx_out, (size_t)n_out);
            if (res == ESP_OK) {
                if (seq == 1) {
                    /* Repeat seq=1 once after ARP warm-up; receiver dedupes identical seq=1 idempotently. */
                    vTaskDelay(pdMS_TO_TICKS(150));
                    (void)send_udp_qnx(s_cfg.qnx_ingress_port, s_tx_out, (size_t)n_out);
                }
                s_obs_seq = seq;
            }
        }
    }
    xSemaphoreGive(s_tx_lock);
    return res;
}
