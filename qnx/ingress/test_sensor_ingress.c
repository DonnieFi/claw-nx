#if !defined(__QNX__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include <arpa/inet.h>
#include <assert.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "clawx_engine.h"
#include "hmac_sha256.h"
#include "sensor_ingress.h"

static const clawx_peer_auth_t TEST_ESP_AUTH = {
    "esp8266.office.1",
    "room.office.dht11",
    "test-esp8266-office",
    "test-only-fixture-key-esp8266-office-not-a-secret"
};

static bool has_action(const clawx_output_t *out, clawx_action_kind_t kind) {
    size_t i;
    for (i = 0; i < out->count; ++i) {
        if (out->items[i].kind == kind) {
            return true;
        }
    }
    return false;
}

static bool has_drop(const clawx_output_t *out, clawx_drop_reason_t reason) {
    size_t i;
    for (i = 0; i < out->count; ++i) {
        if (out->items[i].kind == CLAWX_ACT_EVENT_DROPPED && out->items[i].drop_reason == reason) {
            return true;
        }
    }
    return false;
}

static void send_udp(uint16_t port, const void *buf, size_t len) {
    int fd;
    struct sockaddr_in dst;
    ssize_t sent;

    fd = socket(AF_INET, SOCK_DGRAM, 0);
    assert(fd >= 0);

    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(port);
    assert(inet_pton(AF_INET, "127.0.0.1", &dst.sin_addr) == 1);

    sent = sendto(fd, buf, len, 0, (struct sockaddr *)&dst, sizeof(dst));
    assert(sent == (ssize_t)len);
    close(fd);
}

static void test_rfc4231_hmac_and_sha256(void) {
    uint8_t digest[CLAWX_SHA256_BYTES];
    char hex[CLAWX_SHA256_HEX_LEN + 1];
    uint8_t key1[20];
    static const char *data1 = "Hi There";
    static const char *key2 = "Jefe";
    static const char *data2 = "what do ya want for nothing?";

    /* SHA-256("abc") */
    clawx_sha256((const uint8_t *)"abc", 3, digest);
    assert(digest[0] == 0xba && digest[1] == 0x78 && digest[2] == 0x16 && digest[31] == 0xad);

    /* RFC 4231 Test Case 1 */
    memset(key1, 0x0b, sizeof(key1));
    clawx_hmac_sha256_hex(key1, sizeof(key1), (const uint8_t *)data1, strlen(data1), hex);
    assert(strcmp(hex, "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7") == 0);

    /* RFC 4231 Test Case 2 */
    clawx_hmac_sha256_hex(
        (const uint8_t *)key2,
        strlen(key2),
        (const uint8_t *)data2,
        strlen(data2),
        hex
    );
    assert(strcmp(hex, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843") == 0);
}

static void test_protocol_v1_fixture_parity(void) {
    /* Exact canonical JSON of protocol/v1/fixtures/valid/obs_esp8266_room.json (signed by Python validator). */
    static const char *fixture_canonical =
        "{\"auth\":{\"key_id\":\"test-esp8266-office\","
        "\"mac\":\"695ed81fd565f88be509a4de2a414abdf8e8d6d7d9c3095e98e697a9ba7211a7\","
        "\"scheme\":\"hmac-sha256\"},"
        "\"boot_id\":\"esp-boot-001\",\"device_id\":\"esp8266.office.1\","
        "\"entity_id\":\"room.office.dht11\",\"freshness_ttl_ms\":30000,"
        "\"kind\":\"sensor_observation\",\"locality\":\"local_lan\","
        "\"location_scope\":\"indoor\",\"observed_mono_ms\":10000,"
        "\"observed_utc\":\"2026-11-19T21:00:10Z\",\"peer_id\":\"esp8266.office.1\","
        "\"quality\":\"ok\",\"readings\":{\"humidity_pct\":46,\"temp_c\":27.4},"
        "\"schema_version\":\"1.0.0\",\"sent_mono_ms\":10050,"
        "\"sent_utc\":\"2026-11-19T21:00:10Z\",\"seq\":1,"
        "\"units\":{\"humidity_pct\":\"%RH\",\"temp_c\":\"degC\"}}";
    clawx_parsed_obs_t parsed;
    clawx_ingress_status_t st;

    st = clawx_parse_and_verify_obs(fixture_canonical, strlen(fixture_canonical), &TEST_ESP_AUTH, &parsed);
    assert(st == CLAWX_INGRESS_OK);
    assert(strcmp(parsed.obs.boot_id, "esp-boot-001") == 0);
    assert(parsed.obs.seq == 1);
    assert(parsed.obs.observed_ms == 10000);
    assert(parsed.sent_mono_ms == 10050);
    assert(parsed.obs.freshness_ttl_ms == 30000);
    assert(parsed.obs.temp_mc == 27400);
    assert(parsed.humidity_mpct == 46000);
    assert(parsed.obs.quality == CLAWX_QUALITY_OK);
    assert(!parsed.is_outdoor);
}

static void test_auth_spoof_nul_and_size_rejection(void) {
    char frame[CLAWX_MAX_MSG_BYTES + 1];
    char tampered[CLAWX_MAX_MSG_BYTES + 1];
    char nul_frame[CLAWX_MAX_MSG_BYTES + 1];
    clawx_parsed_obs_t parsed;
    clawx_peer_auth_t wrong_entity_sender = TEST_ESP_AUTH;
    clawx_peer_auth_t wrong_key_sender = TEST_ESP_AUTH;
    char *mac_pos;
    int len;

    len = clawx_format_signed_obs(
        frame,
        sizeof(frame),
        &TEST_ESP_AUTH,
        "esp-boot-100",
        1,
        5000,
        "2026-11-20T12:00:05Z",
        30000,
        24500,
        45
    );
    assert(len > 0);
    assert(clawx_parse_and_verify_obs(frame, (size_t)len, &TEST_ESP_AUTH, &parsed) == CLAWX_INGRESS_OK);
    assert(parsed.obs.temp_mc == 24500);

    /* 1. Forged MAC (1-char flip) */
    memcpy(tampered, frame, (size_t)len + 1);
    mac_pos = strstr(tampered, "\"mac\":\"");
    assert(mac_pos != NULL);
    mac_pos[7] = (mac_pos[7] == 'a') ? 'b' : 'a';
    assert(clawx_parse_and_verify_obs(tampered, (size_t)len, &TEST_ESP_AUTH, &parsed) == CLAWX_INGRESS_ERR_AUTH);

    /* 2. Wrong key_id */
    wrong_key_sender.key_id = "test-buoy-office";
    len = clawx_format_signed_obs(
        frame,
        sizeof(frame),
        &wrong_key_sender,
        "esp-boot-100",
        2,
        10000,
        "2026-11-20T12:00:10Z",
        30000,
        24500,
        45
    );
    assert(len > 0);
    assert(clawx_parse_and_verify_obs(frame, (size_t)len, &TEST_ESP_AUTH, &parsed) == CLAWX_INGRESS_ERR_AUTH);

    /* 3. Cross-entity spoof signed with valid key */
    wrong_entity_sender.entity_id = "room.kitchen.dht11";
    len = clawx_format_signed_obs(
        frame,
        sizeof(frame),
        &wrong_entity_sender,
        "esp-boot-100",
        3,
        15000,
        "2026-11-20T12:00:15Z",
        30000,
        24500,
        45
    );
    assert(len > 0);
    assert(clawx_parse_and_verify_obs(frame, (size_t)len, &TEST_ESP_AUTH, &parsed) == CLAWX_INGRESS_ERR_ENTITY);

    /* 4. Embedded NUL byte rejected */
    len = clawx_format_signed_obs(
        nul_frame,
        sizeof(nul_frame),
        &TEST_ESP_AUTH,
        "esp-boot-100",
        4,
        20000,
        "2026-11-20T12:00:20Z",
        30000,
        24500,
        45
    );
    assert(len > 10);
    nul_frame[len - 2] = '\0';
    assert(clawx_parse_and_verify_obs(nul_frame, (size_t)len, &TEST_ESP_AUTH, &parsed) == CLAWX_INGRESS_ERR_PARSE);

    /* 5. Oversized payload rejected */
    assert(clawx_parse_and_verify_obs(frame, CLAWX_MAX_MSG_BYTES + 1, &TEST_ESP_AUTH, &parsed) == CLAWX_INGRESS_ERR_SIZE);
}

static void test_udp_loopback_lifecycle(void) {
    uint16_t port = 0;
    int sock_fd;
    clawx_engine_t eng;
    clawx_output_t out;
    clawx_ingress_status_t st;
    char frame[CLAWX_MAX_MSG_BYTES + 1];
    char oversized[CLAWX_MAX_MSG_BYTES + 16];
    int len;
    int rc;

    sock_fd = clawx_udp_bind("127.0.0.1", 0, &port);
    assert(sock_fd >= 0);
    assert(port > 0);

    clawx_engine_init(&eng, NULL);

    /* 1. Signed UDP observation with ESP8266 monotonic clock (5s) vs QNX monotonic clock (7200s) */
    len = clawx_format_signed_obs(
        frame,
        sizeof(frame),
        &TEST_ESP_AUTH,
        "esp-boot-001",
        1,
        5000,
        "2026-11-20T12:00:05Z",
        30000,
        24200,
        44
    );
    assert(len > 0);
    send_udp(port, frame, (size_t)len);

    rc = clawx_udp_poll_step(sock_fd, 200, &TEST_ESP_AUTH, &eng, 7200000, &out, &st);
    assert(rc == 1);
    assert(st == CLAWX_INGRESS_OK);
    assert(eng.state == CLAWX_STATE_NORMAL);
    assert(eng.indoor.seen && eng.indoor.fresh);
    assert(eng.indoor.observed_ms == 7200000);
    assert(eng.indoor.temp_mc == 24200);

    /* 2. Duplicate seq=1 dropped */
    send_udp(port, frame, (size_t)len);
    rc = clawx_udp_poll_step(sock_fd, 200, &TEST_ESP_AUTH, &eng, 7205000, &out, &st);
    assert(rc == 1);
    assert(st == CLAWX_INGRESS_OK);
    assert(has_drop(&out, CLAWX_DROP_DUPLICATE_OBS));

    /* 3. seq=3 accepted, then out-of-order seq=2 dropped */
    len = clawx_format_signed_obs(
        frame,
        sizeof(frame),
        &TEST_ESP_AUTH,
        "esp-boot-001",
        3,
        15000,
        "2026-11-20T12:00:15Z",
        30000,
        25100,
        45
    );
    send_udp(port, frame, (size_t)len);
    rc = clawx_udp_poll_step(sock_fd, 200, &TEST_ESP_AUTH, &eng, 7210000, &out, &st);
    assert(rc == 1 && st == CLAWX_INGRESS_OK);
    assert(eng.indoor.last_seq == 3 && eng.indoor.temp_mc == 25100);

    len = clawx_format_signed_obs(
        frame,
        sizeof(frame),
        &TEST_ESP_AUTH,
        "esp-boot-001",
        2,
        10000,
        "2026-11-20T12:00:10Z",
        30000,
        24800,
        45
    );
    send_udp(port, frame, (size_t)len);
    rc = clawx_udp_poll_step(sock_fd, 200, &TEST_ESP_AUTH, &eng, 7212000, &out, &st);
    assert(rc == 1 && st == CLAWX_INGRESS_OK);
    assert(has_drop(&out, CLAWX_DROP_OUT_OF_ORDER_OBS));
    assert(eng.indoor.temp_mc == 25100);

    /* 4. Oversized UDP packet rejected cleanly without mutating engine */
    memset(oversized, 'x', sizeof(oversized));
    send_udp(port, oversized, sizeof(oversized));
    rc = clawx_udp_poll_step(sock_fd, 200, &TEST_ESP_AUTH, &eng, 7213000, &out, &st);
    assert(rc == 1);
    assert(st == CLAWX_INGRESS_ERR_SIZE);
    assert(eng.indoor.temp_mc == 25100);

    /* 5. Sub-TTL silence does not trigger spurious unavailable or drop */
    rc = clawx_udp_poll_step(sock_fd, 15, &TEST_ESP_AUTH, &eng, 7235000, &out, &st);
    assert(rc == 0);
    assert(eng.state == CLAWX_STATE_NORMAL);
    assert(eng.indoor.fresh);
    assert(out.count == 0);

    /* 6. Silence past freshness_ttl_ms (7210000 + 30000 = 7240000) -> UNAVAILABLE (never cooling) */
    rc = clawx_udp_poll_step(sock_fd, 15, &TEST_ESP_AUTH, &eng, 7240001, &out, &st);
    assert(rc == 0);
    assert(eng.state == CLAWX_STATE_UNAVAILABLE);
    assert(!eng.indoor.fresh);
    assert(has_action(&out, CLAWX_ACT_BUOY_UNAVAILABLE));

    /* 7. Reconnect with new boot_id but invalid seq=2 is rejected */
    len = clawx_format_signed_obs(
        frame,
        sizeof(frame),
        &TEST_ESP_AUTH,
        "esp-boot-002",
        2,
        4000,
        "2026-11-20T12:01:00Z",
        30000,
        24000,
        42
    );
    send_udp(port, frame, (size_t)len);
    rc = clawx_udp_poll_step(sock_fd, 200, &TEST_ESP_AUTH, &eng, 7250000, &out, &st);
    assert(rc == 1 && st == CLAWX_INGRESS_OK);
    assert(has_drop(&out, CLAWX_DROP_INVALID_REBOOT_SEQ));
    assert(eng.state == CLAWX_STATE_UNAVAILABLE);

    /* 8. Reconnect with new boot_id and seq=1 restores NORMAL + CLAWX_ACT_BUOY_CLEAR */
    len = clawx_format_signed_obs(
        frame,
        sizeof(frame),
        &TEST_ESP_AUTH,
        "esp-boot-002",
        1,
        4000,
        "2026-11-20T12:01:05Z",
        30000,
        24000,
        42
    );
    send_udp(port, frame, (size_t)len);
    rc = clawx_udp_poll_step(sock_fd, 200, &TEST_ESP_AUTH, &eng, 7255000, &out, &st);
    assert(rc == 1 && st == CLAWX_INGRESS_OK);
    assert(eng.state == CLAWX_STATE_NORMAL);
    assert(eng.indoor.fresh);
    assert(eng.indoor.temp_mc == 24000);
    assert(has_action(&out, CLAWX_ACT_BUOY_CLEAR));

    close(sock_fd);
}

static void test_pre_stale_observation_after_boot(void) {
    /* Sender buffered a 45s-old reading (ttl=30s) when QNX itself only booted 1s ago (now_ms=1000). */
    clawx_engine_t eng;
    clawx_parsed_obs_t parsed;
    clawx_output_t out;

    clawx_engine_init(&eng, NULL);
    memset(&parsed, 0, sizeof(parsed));
    strcpy(parsed.obs.boot_id, "esp-boot-009");
    parsed.obs.seq = 1;
    parsed.obs.observed_ms = 5000;
    parsed.sent_mono_ms = 50000; /* 45s old > 30s TTL */
    parsed.obs.freshness_ttl_ms = 30000;
    parsed.obs.temp_mc = 28000;
    parsed.obs.quality = CLAWX_QUALITY_OK;

    clawx_ingress_apply_obs(&eng, &parsed, 1000, &out);
    assert(eng.state == CLAWX_STATE_UNAVAILABLE);
    assert(!eng.indoor.fresh);
    assert(has_action(&out, CLAWX_ACT_BUOY_UNAVAILABLE));
}

static void test_unavailable_quality_frame(void) {
    static const char *unsigned_unavail =
        "{\"auth\":{\"key_id\":\"test-esp8266-office\",\"scheme\":\"hmac-sha256\"},"
        "\"boot_id\":\"esp-boot-010\",\"device_id\":\"esp8266.office.1\","
        "\"entity_id\":\"room.office.dht11\",\"freshness_ttl_ms\":30000,"
        "\"kind\":\"sensor_observation\",\"locality\":\"local_lan\","
        "\"location_scope\":\"indoor\",\"observed_mono_ms\":15000,"
        "\"observed_utc\":\"1970-01-01T00:00:15Z\",\"peer_id\":\"esp8266.office.1\","
        "\"quality\":\"unavailable\",\"readings\":{},\"schema_version\":\"1.0.0\","
        "\"sent_mono_ms\":15000,\"sent_utc\":\"1970-01-01T00:00:15Z\","
        "\"seq\":1,\"units\":{}}";
    char mac_hex[CLAWX_SHA256_HEX_LEN + 1];
    char signed_unavail[CLAWX_MAX_MSG_BYTES + 1];
    clawx_parsed_obs_t parsed;
    clawx_engine_t eng;
    clawx_output_t out;
    int n;

    clawx_hmac_sha256_hex(
        (const uint8_t *)TEST_ESP_AUTH.secret,
        strlen(TEST_ESP_AUTH.secret),
        (const uint8_t *)unsigned_unavail,
        strlen(unsigned_unavail),
        mac_hex
    );
    n = snprintf(
        signed_unavail,
        sizeof(signed_unavail),
        "{\"auth\":{\"key_id\":\"test-esp8266-office\",\"mac\":\"%s\",\"scheme\":\"hmac-sha256\"},"
        "\"boot_id\":\"esp-boot-010\",\"device_id\":\"esp8266.office.1\","
        "\"entity_id\":\"room.office.dht11\",\"freshness_ttl_ms\":30000,"
        "\"kind\":\"sensor_observation\",\"locality\":\"local_lan\","
        "\"location_scope\":\"indoor\",\"observed_mono_ms\":15000,"
        "\"observed_utc\":\"1970-01-01T00:00:15Z\",\"peer_id\":\"esp8266.office.1\","
        "\"quality\":\"unavailable\",\"readings\":{},\"schema_version\":\"1.0.0\","
        "\"sent_mono_ms\":15000,\"sent_utc\":\"1970-01-01T00:00:15Z\","
        "\"seq\":1,\"units\":{}}",
        mac_hex
    );
    assert(n > 0);
    assert(clawx_parse_and_verify_obs(signed_unavail, (size_t)n, &TEST_ESP_AUTH, &parsed) == CLAWX_INGRESS_OK);
    assert(parsed.obs.quality == CLAWX_QUALITY_UNAVAILABLE);

    clawx_engine_init(&eng, NULL);
    clawx_ingress_apply_obs(&eng, &parsed, 15000, &out);
    assert(eng.state == CLAWX_STATE_UNAVAILABLE);
    assert(has_action(&out, CLAWX_ACT_BUOY_UNAVAILABLE));
}

static void test_early_boot_age_and_key_smuggling_and_stale_starvation(void) {
    /* 1. Early-boot fresh observation (20s old, 30s TTL) at now_ms=5000 must expire at ~15001, not 30001. */
    clawx_engine_t eng;
    clawx_parsed_obs_t parsed;
    clawx_output_t out;

    clawx_engine_init(&eng, NULL);
    memset(&parsed, 0, sizeof(parsed));
    strcpy(parsed.obs.boot_id, "esp-boot-011");
    parsed.obs.seq = 1;
    parsed.obs.observed_ms = 5000;
    parsed.sent_mono_ms = 25000; /* 20s old */
    parsed.obs.freshness_ttl_ms = 30000;
    parsed.obs.temp_mc = 24000;
    parsed.obs.quality = CLAWX_QUALITY_OK;

    clawx_ingress_apply_obs(&eng, &parsed, 5000, &out);
    assert(eng.indoor.fresh);
    assert(eng.indoor.observed_ms == 0);
    assert(eng.indoor.freshness_ttl_ms == 15000);
    clawx_ingress_check_stale(&eng, 15000, &out);
    assert(eng.indoor.fresh);
    clawx_ingress_check_stale(&eng, 15001, &out);
    assert(!eng.indoor.fresh && eng.state == CLAWX_STATE_UNAVAILABLE);

    /* 2. Nested readings:{"seq":999} must NOT shadow top-level seq:7. */
    {
        static const char *uns =
            "{\"auth\":{\"key_id\":\"test-esp8266-office\",\"scheme\":\"hmac-sha256\"},"
            "\"boot_id\":\"esp-boot-012\",\"device_id\":\"esp8266.office.1\","
            "\"entity_id\":\"room.office.dht11\",\"freshness_ttl_ms\":30000,"
            "\"kind\":\"sensor_observation\",\"locality\":\"local_lan\","
            "\"location_scope\":\"indoor\",\"observed_mono_ms\":1000,"
            "\"observed_utc\":\"2026-11-20T12:00:01Z\",\"peer_id\":\"esp8266.office.1\","
            "\"quality\":\"ok\",\"readings\":{\"seq\":999,\"temp_c\":25.5},"
            "\"schema_version\":\"1.0.0\",\"sent_mono_ms\":1000,"
            "\"sent_utc\":\"2026-11-20T12:00:01Z\",\"seq\":7,"
            "\"units\":{\"temp_c\":\"degC\"}}";
        char mac_hex[CLAWX_SHA256_HEX_LEN + 1];
        char signed_msg[CLAWX_MAX_MSG_BYTES + 1];
        int n;

        clawx_hmac_sha256_hex(
            (const uint8_t *)TEST_ESP_AUTH.secret,
            strlen(TEST_ESP_AUTH.secret),
            (const uint8_t *)uns,
            strlen(uns),
            mac_hex
        );
        n = snprintf(
            signed_msg,
            sizeof(signed_msg),
            "{\"auth\":{\"key_id\":\"test-esp8266-office\",\"mac\":\"%s\",\"scheme\":\"hmac-sha256\"},"
            "\"boot_id\":\"esp-boot-012\",\"device_id\":\"esp8266.office.1\","
            "\"entity_id\":\"room.office.dht11\",\"freshness_ttl_ms\":30000,"
            "\"kind\":\"sensor_observation\",\"locality\":\"local_lan\","
            "\"location_scope\":\"indoor\",\"observed_mono_ms\":1000,"
            "\"observed_utc\":\"2026-11-20T12:00:01Z\",\"peer_id\":\"esp8266.office.1\","
            "\"quality\":\"ok\",\"readings\":{\"seq\":999,\"temp_c\":25.5},"
            "\"schema_version\":\"1.0.0\",\"sent_mono_ms\":1000,"
            "\"sent_utc\":\"2026-11-20T12:00:01Z\",\"seq\":7,"
            "\"units\":{\"temp_c\":\"degC\"}}",
            mac_hex
        );
        assert(n > 0);
        assert(clawx_parse_and_verify_obs(signed_msg, (size_t)n, &TEST_ESP_AUTH, &parsed) == CLAWX_INGRESS_OK);
        assert(parsed.obs.seq == 7);
    }

    /* 3. Rejected UDP packets arriving after TTL must NOT starve staleness detection. */
    {
        uint16_t port = 0;
        int sock_fd = clawx_udp_bind("127.0.0.1", 0, &port);
        clawx_ingress_status_t st;
        char frame[CLAWX_MAX_MSG_BYTES + 1];
        int len;

        assert(sock_fd >= 0);
        clawx_engine_init(&eng, NULL);
        len = clawx_format_signed_obs(
            frame, sizeof(frame), &TEST_ESP_AUTH, "esp-boot-013", 1, 1000,
            "2026-11-20T12:00:01Z", 30000, 24000, 45
        );
        send_udp(port, frame, (size_t)len);
        assert(clawx_udp_poll_step(sock_fd, 200, &TEST_ESP_AUTH, &eng, 10000, &out, &st) == 1);
        assert(eng.indoor.fresh);

        /* Flood a rejected garbage packet after TTL expired: staleness must still fire. */
        send_udp(port, "bad-json", 8);
        assert(clawx_udp_poll_step(sock_fd, 200, &TEST_ESP_AUTH, &eng, 40001, &out, &st) == 1);
        assert(st == CLAWX_INGRESS_ERR_PARSE);
        assert(!eng.indoor.fresh && eng.state == CLAWX_STATE_UNAVAILABLE);
        assert(has_action(&out, CLAWX_ACT_BUOY_UNAVAILABLE));
        close(sock_fd);
    }
}

int main(void) {
    test_rfc4231_hmac_and_sha256();
    test_protocol_v1_fixture_parity();
    test_auth_spoof_nul_and_size_rejection();
    test_udp_loopback_lifecycle();
    test_pre_stale_observation_after_boot();
    test_unavailable_quality_frame();
    test_early_boot_age_and_key_smuggling_and_stale_starvation();
    printf("qnx/ingress: all 7 sensor ingress test suites passed\n");
    return 0;
}
