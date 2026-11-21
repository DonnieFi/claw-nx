#if !defined(__QNX__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include <arpa/inet.h>
#include <assert.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "buoy_bridge.h"
#include "clawx_engine.h"
#include "sensor_ingress.h"

static const clawx_qnx_signer_t TEST_QNX = {
    "qnx.orchestrator",
    "test-qnx-orchestrator",
    "test-only-fixture-key-qnx-orchestrator-not-a-secret"
};

static const char *OFFICE_SECRET = "test-only-fixture-key-buoy-office-not-a-secret";
static const char *KITCHEN_SECRET = "test-only-fixture-key-buoy-kitchen-not-a-secret";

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

static ssize_t recv_udp(int fd, char *buf, size_t cap) {
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    assert(poll(&pfd, 1, 300) == 1);
    return recvfrom(fd, buf, cap, 0, NULL, NULL);
}

static void test_protocol_v1_buoy_fixture_parity(void) {
    /* Exact canonical JSON of protocol/v1/fixtures/valid/{cmd_buoy_warning1,receipt_buoy_applied,ack_buoy_touch}.json */
    static const char *cmd_fixture =
        "{\"action\":\"display_alert\",\"auth\":{\"key_id\":\"test-qnx-orchestrator\","
        "\"mac\":\"fb3779250b73a6dba6e426250ee81849259059b0c20a226ab735a871cac267ff\","
        "\"scheme\":\"hmac-sha256\"},\"command_id\":\"cmd-ev1-rev1-buoy\","
        "\"event_id\":1,\"expires_mono_ms\":40000,\"expires_utc\":\"2026-11-19T21:00:40Z\","
        "\"idempotency_key\":\"ev1-rev1-buoy.office.1-display_alert\","
        "\"issued_mono_ms\":25000,\"issued_utc\":\"2026-11-19T21:00:25Z\","
        "\"kind\":\"actuator_command\",\"locality\":\"local_lan\","
        "\"params\":{\"ack_deadline_mono_ms\":40000,\"classification\":\"room_incident\","
        "\"level\":\"warning_1\",\"mascot\":\"dex_hot_default\"},"
        "\"peer_id\":\"qnx.orchestrator\",\"revision\":1,\"schema_version\":\"1.0.0\","
        "\"sent_mono_ms\":25005,\"sent_utc\":\"2026-11-19T21:00:25Z\","
        "\"target_device_id\":\"buoy.office.1\",\"target_entity_id\":\"buoy.office\"}";

    static const char *receipt_fixture =
        "{\"applied_mono_ms\":25040,\"auth\":{\"key_id\":\"test-buoy-office\","
        "\"mac\":\"99c8adb5c9d3f30dd54c37391596944f7372b4a68217e797f41b7afe04f94e78\","
        "\"scheme\":\"hmac-sha256\"},\"command_id\":\"cmd-ev1-rev1-buoy\","
        "\"device_id\":\"buoy.office.1\",\"event_id\":1,\"kind\":\"command_receipt\","
        "\"peer_id\":\"buoy.office.1\",\"reason\":\"rendered_dex_hot_default\","
        "\"receipt_id\":\"rcpt-ev1-rev1-buoy\",\"revision\":1,\"schema_version\":\"1.0.0\","
        "\"sent_mono_ms\":25045,\"sent_utc\":\"2026-11-19T21:00:25Z\",\"stage\":\"applied\"}";

    static const char *ack_fixture =
        "{\"ack_id\":\"ack-ev1-buoy-office\",\"acked_mono_ms\":31000,"
        "\"acked_utc\":\"2026-11-19T21:00:31Z\",\"auth\":{\"key_id\":\"test-buoy-office\","
        "\"mac\":\"c44814505e1c419f5cb6c329738395f4276554b48cbfa5c09a8cfce3fe4d8db9\","
        "\"scheme\":\"hmac-sha256\"},\"boot_id\":\"buoy-boot-001\","
        "\"device_id\":\"buoy.office.1\",\"entity_id\":\"buoy.office\",\"event_id\":1,"
        "\"kind\":\"ack_event\",\"peer_id\":\"buoy.office.1\",\"revision\":1,"
        "\"schema_version\":\"1.0.0\",\"sent_mono_ms\":31010,"
        "\"sent_utc\":\"2026-11-19T21:00:31Z\",\"seq\":2}";

    clawx_buoy_hub_t hub;
    clawx_buoy_inbound_t in;

    assert(clawx_buoy_verify_cmd(cmd_fixture, strlen(cmd_fixture), &TEST_QNX, "buoy.office.1", "buoy.office"));
    assert(!clawx_buoy_verify_cmd(cmd_fixture, strlen(cmd_fixture), &TEST_QNX, "buoy.kitchen.1", "buoy.kitchen"));

    clawx_buoy_hub_init(&hub, &TEST_QNX);
    assert(clawx_buoy_hub_add(&hub, "buoy.office.1", "buoy.office", "test-buoy-office", OFFICE_SECRET, "127.0.0.1", 41299));

    assert(clawx_buoy_parse_inbound(&hub, receipt_fixture, strlen(receipt_fixture), &in) == CLAWX_BUOY_OK);
    assert(in.kind == CLAWX_BUOY_MSG_RECEIPT);
    assert(in.event_id == 1 && in.revision == 1);
    assert(strcmp(in.stage, "applied") == 0);
    assert(hub.buoys[0].applied_count == 1);

    assert(clawx_buoy_parse_inbound(&hub, ack_fixture, strlen(ack_fixture), &in) == CLAWX_BUOY_OK);
    assert(in.kind == CLAWX_BUOY_MSG_ACK);
    assert(in.event_id == 1 && in.revision == 1 && in.seq == 2);
    assert(strcmp(in.boot_id, "buoy-boot-001") == 0);
}

static void test_auth_spoof_replay_and_size_rejection(void) {
    clawx_buoy_hub_t hub;
    clawx_buoy_inbound_t in;
    clawx_buoy_peer_t spoof_entity;
    char buf[CLAWX_BUOY_MAX_MSG_BYTES + 1];
    char *mac_pos;
    int len;

    clawx_buoy_hub_init(&hub, &TEST_QNX);
    assert(clawx_buoy_hub_add(&hub, "buoy.office.1", "buoy.office", "test-buoy-office", OFFICE_SECRET, "127.0.0.1", 41299));

    /* Forged MAC rejected */
    len = clawx_buoy_format_ack(
        buf, sizeof(buf), &hub.buoys[0], "ack-1", 1, 1, "buoy-boot-1", 1, 1000, "2026-11-20T12:00:01Z"
    );
    assert(len > 0);
    mac_pos = strstr(buf, "\"mac\":\"");
    assert(mac_pos != NULL);
    mac_pos[7] = (mac_pos[7] == '0') ? '1' : '0';
    assert(clawx_buoy_parse_inbound(&hub, buf, (size_t)len, &in) == CLAWX_BUOY_ERR_AUTH);

    /* Cross-entity spoof signed with valid Buoy key rejected */
    spoof_entity = hub.buoys[0];
    spoof_entity.entity_id = "buoy.kitchen";
    len = clawx_buoy_format_ack(
        buf, sizeof(buf), &spoof_entity, "ack-2", 1, 1, "buoy-boot-1", 1, 1000, "2026-11-20T12:00:01Z"
    );
    assert(len > 0);
    assert(clawx_buoy_parse_inbound(&hub, buf, (size_t)len, &in) == CLAWX_BUOY_ERR_ENTITY);

    /* Embedded NUL rejected */
    len = clawx_buoy_format_ack(
        buf, sizeof(buf), &hub.buoys[0], "ack-3", 1, 1, "buoy-boot-1", 1, 1000, "2026-11-20T12:00:01Z"
    );
    buf[len - 2] = '\0';
    assert(clawx_buoy_parse_inbound(&hub, buf, (size_t)len, &in) == CLAWX_BUOY_ERR_PARSE);

    /* Oversized payload rejected */
    assert(clawx_buoy_parse_inbound(&hub, buf, CLAWX_BUOY_MAX_MSG_BYTES + 1, &in) == CLAWX_BUOY_ERR_SIZE);
}

static void test_two_buoy_offline_alert_and_ack_fanout(void) {
    uint16_t hub_port = 0;
    uint16_t office_port = 0;
    uint16_t kitchen_port = 0;
    int hub_fd = clawx_udp_bind("127.0.0.1", 0, &hub_port);
    int office_fd = clawx_udp_bind("127.0.0.1", 0, &office_port);
    int kitchen_fd = clawx_udp_bind("127.0.0.1", 0, &kitchen_port);
    clawx_buoy_hub_t hub;
    clawx_engine_t eng;
    clawx_config_t cfg;
    clawx_obs_t obs;
    clawx_output_t out;
    clawx_buoy_inbound_t in;
    clawx_buoy_status_t st;
    char pkt[CLAWX_BUOY_MAX_MSG_BYTES + 1];
    char msg[CLAWX_BUOY_MAX_MSG_BYTES + 1];
    ssize_t n;
    int sent;
    int len;

    assert(hub_fd >= 0 && office_fd >= 0 && kitchen_fd >= 0);

    clawx_buoy_hub_init(&hub, &TEST_QNX);
    assert(clawx_buoy_hub_add(&hub, "buoy.office.1", "buoy.office", "test-buoy-office", OFFICE_SECRET, "127.0.0.1", office_port));
    assert(clawx_buoy_hub_add(&hub, "buoy.kitchen.1", "buoy.kitchen", "test-buoy-kitchen", KITCHEN_SECRET, "127.0.0.1", kitchen_port));

    cfg = clawx_default_config();
    cfg.warn1_sustain_ms = 0;
    cfg.recovery_sustain_ms = 0;
    clawx_engine_init(&eng, &cfg);

    /* 1. Trigger WARNING_1 locally (OpenClaw absent) -> fans out display_alert to BOTH Buoys */
    memset(&obs, 0, sizeof(obs));
    strcpy(obs.boot_id, "esp-boot-1");
    obs.seq = 1;
    obs.observed_ms = 10000;
    obs.freshness_ttl_ms = 30000;
    obs.temp_mc = 27500;
    obs.quality = CLAWX_QUALITY_OK;

    clawx_on_indoor_obs(&eng, &obs, 10000, &out);
    assert(eng.state == CLAWX_STATE_WARNING_1);
    assert(eng.event_id == 1 && eng.revision == 1);

    sent = clawx_buoy_dispatch_actions(hub_fd, &hub, &out, 10000, "2026-11-20T12:00:10Z");
    assert(sent == 2);

    /* Both Buoys receive and verify QNX-signed display_alert */
    n = recv_udp(office_fd, pkt, sizeof(pkt) - 1);
    assert(n > 0);
    pkt[n] = '\0';
    assert(clawx_buoy_verify_cmd(pkt, (size_t)n, &TEST_QNX, "buoy.office.1", "buoy.office"));
    assert(strstr(pkt, "\"action\":\"display_alert\"") != NULL);
    assert(strstr(pkt, "\"expires_utc\":\"2026-11-20T12:00:25Z\"") != NULL);

    n = recv_udp(kitchen_fd, pkt, sizeof(pkt) - 1);
    assert(n > 0);
    pkt[n] = '\0';
    assert(clawx_buoy_verify_cmd(pkt, (size_t)n, &TEST_QNX, "buoy.kitchen.1", "buoy.kitchen"));
    assert(strstr(pkt, "\"action\":\"display_alert\"") != NULL);

    /* 2. Both Buoys send signed stage:"applied" command_receipts back to QNX */
    len = clawx_buoy_format_receipt(
        msg, sizeof(msg), &hub.buoys[0], "rcpt-o-1", "cmd-ev1-rev1-buoy.office.1-display_alert",
        1, 1, "applied", 10040, "2026-11-20T12:00:10Z", "rendered_warning_1"
    );
    assert(len > 0);
    send_udp(hub_port, msg, (size_t)len);
    assert(clawx_buoy_poll_step(hub_fd, 200, &hub, &eng, 10050, "2026-11-20T12:00:10Z", &out, &in, &st) == 1);
    assert(st == CLAWX_BUOY_OK && in.kind == CLAWX_BUOY_MSG_RECEIPT);
    assert(hub.buoys[0].applied_count == 1);

    len = clawx_buoy_format_receipt(
        msg, sizeof(msg), &hub.buoys[1], "rcpt-k-1", "cmd-ev1-rev1-buoy.kitchen.1-display_alert",
        1, 1, "applied", 10045, "2026-11-20T12:00:10Z", "rendered_warning_1"
    );
    assert(len > 0);
    send_udp(hub_port, msg, (size_t)len);
    assert(clawx_buoy_poll_step(hub_fd, 200, &hub, &eng, 10055, "2026-11-20T12:00:10Z", &out, &in, &st) == 1);
    assert(st == CLAWX_BUOY_OK && in.kind == CLAWX_BUOY_MSG_RECEIPT);
    assert(hub.buoys[1].applied_count == 1);

    /* 3. Touch ACK on Office Buoy -> engine marks acked (rev 2) & QNX fans out sync_ack to BOTH Buoys */
    len = clawx_buoy_format_ack(
        msg, sizeof(msg), &hub.buoys[0], "ack-ev1-office", 1, 1, "buoy-o-boot-1", 1, 12000, "2026-11-20T12:00:12Z"
    );
    assert(len > 0);
    send_udp(hub_port, msg, (size_t)len);
    assert(clawx_buoy_poll_step(hub_fd, 200, &hub, &eng, 12010, "2026-11-20T12:00:12Z", &out, &in, &st) == 1);
    assert(st == CLAWX_BUOY_OK && in.kind == CLAWX_BUOY_MSG_ACK);
    assert(eng.acked && eng.revision == 2);

    /* Both Office and Kitchen Buoys receive signed sync_ack rev=2 */
    n = recv_udp(office_fd, pkt, sizeof(pkt) - 1);
    assert(n > 0);
    pkt[n] = '\0';
    assert(clawx_buoy_verify_cmd(pkt, (size_t)n, &TEST_QNX, "buoy.office.1", "buoy.office"));
    assert(strstr(pkt, "\"action\":\"sync_ack\"") != NULL);
    assert(strstr(pkt, "\"revision\":2") != NULL);

    n = recv_udp(kitchen_fd, pkt, sizeof(pkt) - 1);
    assert(n > 0);
    pkt[n] = '\0';
    assert(clawx_buoy_verify_cmd(pkt, (size_t)n, &TEST_QNX, "buoy.kitchen.1", "buoy.kitchen"));
    assert(strstr(pkt, "\"action\":\"sync_ack\"") != NULL);
    assert(strstr(pkt, "\"revision\":2") != NULL);

    /* 4. Duplicate ack (seq=1) rejected at replay layer, duplicate receipt rejected,
     *    fresh reboot seq=3 accepted (1st UDP drop tolerant), second Buoy late ack dropped */
    send_udp(hub_port, msg, (size_t)len);
    assert(clawx_buoy_poll_step(hub_fd, 200, &hub, &eng, 12050, "2026-11-20T12:00:12Z", &out, &in, &st) == 1);
    assert(st == CLAWX_BUOY_ERR_REPLAY);

    /* Duplicate command_receipt with same receipt_id must NOT double-increment applied_count */
    len = clawx_buoy_format_receipt(
        msg, sizeof(msg), &hub.buoys[0], "rcpt-o-1", "cmd-ev1-rev1-buoy.office.1-display_alert",
        1, 1, "applied", 10040, "2026-11-20T12:00:10Z", "rendered_warning_1"
    );
    send_udp(hub_port, msg, (size_t)len);
    assert(clawx_buoy_poll_step(hub_fd, 200, &hub, &eng, 12060, "2026-11-20T12:00:12Z", &out, &in, &st) == 1);
    assert(st == CLAWX_BUOY_ERR_REPLAY);
    assert(hub.buoys[0].applied_count == 1);

    /* Fresh reboot boot_id with seq=3 (e.g. seq=1,2 lost over UDP) is accepted cleanly */
    len = clawx_buoy_format_ack(
        msg, sizeof(msg), &hub.buoys[0], "ack-reboot-seq3", 1, 2, "buoy-o-boot-2", 3, 12100, "2026-11-20T12:00:12Z"
    );
    send_udp(hub_port, msg, (size_t)len);
    assert(clawx_buoy_poll_step(hub_fd, 200, &hub, &eng, 12110, "2026-11-20T12:00:12Z", &out, &in, &st) == 1);
    assert(st == CLAWX_BUOY_OK);

    len = clawx_buoy_format_ack(
        msg, sizeof(msg), &hub.buoys[1], "ack-ev1-kitchen-late", 1, 1, "buoy-k-boot-1", 1, 12200, "2026-11-20T12:00:12Z"
    );
    send_udp(hub_port, msg, (size_t)len);
    assert(clawx_buoy_poll_step(hub_fd, 200, &hub, &eng, 12210, "2026-11-20T12:00:12Z", &out, &in, &st) == 1);
    assert(st == CLAWX_BUOY_OK);
    assert(eng.revision == 2); /* Already acked: no extra revision bump or fanout */

    /* 5. Room cools -> clear_alert fanned out to both Buoys */
    obs.seq = 2;
    obs.observed_ms = 20000;
    obs.temp_mc = 24000;
    clawx_on_indoor_obs(&eng, &obs, 20000, &out);
    assert(eng.state == CLAWX_STATE_NORMAL);
    sent = clawx_buoy_dispatch_actions(hub_fd, &hub, &out, 20000, "2026-11-20T12:00:20Z");
    assert(sent == 2);

    n = recv_udp(office_fd, pkt, sizeof(pkt) - 1);
    assert(n > 0);
    pkt[n] = '\0';
    assert(strstr(pkt, "\"action\":\"clear_alert\"") != NULL);

    n = recv_udp(kitchen_fd, pkt, sizeof(pkt) - 1);
    assert(n > 0);
    pkt[n] = '\0';
    assert(strstr(pkt, "\"action\":\"clear_alert\"") != NULL);

    close(hub_fd);
    close(office_fd);
    close(kitchen_fd);
}

static void test_unavailable_rev_floor_and_key_smuggling(void) {
    clawx_buoy_hub_t hub;
    clawx_action_t act;
    clawx_buoy_inbound_t in;
    char cmd_buf[CLAWX_BUOY_MAX_MSG_BYTES + 1];
    char rcpt_buf[CLAWX_BUOY_MAX_MSG_BYTES + 1];
    int len;

    clawx_buoy_hub_init(&hub, &TEST_QNX);
    assert(clawx_buoy_hub_add(&hub, "buoy.office.1", "buoy.office", "test-buoy-office", OFFICE_SECRET, "127.0.0.1", 41299));

    /* NORMAL -> UNAVAILABLE emits action.revision=0 from engine; wire protocol must use revision >= 1. */
    memset(&act, 0, sizeof(act));
    act.kind = CLAWX_ACT_BUOY_UNAVAILABLE;
    act.state = CLAWX_STATE_UNAVAILABLE;
    act.event_id = 0;
    act.revision = 0;
    len = clawx_buoy_format_cmd(cmd_buf, sizeof(cmd_buf), &TEST_QNX, &hub.buoys[0], &act, 5000, "2026-11-20T12:00:05Z", NULL);
    assert(len > 0);
    assert(strstr(cmd_buf, "\"revision\":1") != NULL);
    assert(clawx_buoy_verify_cmd(cmd_buf, (size_t)len, &TEST_QNX, "buoy.office.1", "buoy.office"));

    /* Matching Buoy receipt with revision=1 and long command_id (>64 chars) parses cleanly. */
    len = clawx_buoy_format_receipt(
        rcpt_buf,
        sizeof(rcpt_buf),
        &hub.buoys[0],
        "rcpt-unavail-1",
        "cmd-ev0-rev1-buoy.office.1.long-room-name-display_unavailable",
        0,
        1,
        "applied",
        5020,
        "2026-11-20T12:00:05Z",
        "display_unavailable"
    );
    assert(len > 0);
    assert(clawx_buoy_parse_inbound(&hub, rcpt_buf, (size_t)len, &in) == CLAWX_BUOY_OK);
    assert(in.kind == CLAWX_BUOY_MSG_RECEIPT && in.revision == 1);

    /* Nested params:{"target_device_id":"buoy.office.1"} must NOT fool top-level target check. */
    {
        static const char *smuggled =
            "{\"action\":\"display_alert\",\"auth\":{\"key_id\":\"test-qnx-orchestrator\","
            "\"mac\":\"0000000000000000000000000000000000000000000000000000000000000000\","
            "\"scheme\":\"hmac-sha256\"},\"command_id\":\"cmd-1\",\"event_id\":1,"
            "\"expires_mono_ms\":2000,\"expires_utc\":\"2026-11-20T12:00:02Z\","
            "\"idempotency_key\":\"k1\",\"issued_mono_ms\":1000,\"issued_utc\":\"2026-11-20T12:00:01Z\","
            "\"kind\":\"actuator_command\",\"locality\":\"local_lan\","
            "\"params\":{\"target_device_id\":\"buoy.office.1\"},\"peer_id\":\"qnx.orchestrator\","
            "\"revision\":1,\"schema_version\":\"1.0.0\",\"sent_mono_ms\":1000,"
            "\"sent_utc\":\"2026-11-20T12:00:01Z\",\"target_device_id\":\"buoy.kitchen.1\","
            "\"target_entity_id\":\"buoy.office\"}";
        assert(!clawx_buoy_verify_cmd(smuggled, strlen(smuggled), &TEST_QNX, "buoy.office.1", "buoy.office"));
    }
}

int main(void) {
    test_protocol_v1_buoy_fixture_parity();
    test_auth_spoof_replay_and_size_rejection();
    test_two_buoy_offline_alert_and_ack_fanout();
    test_unavailable_rev_floor_and_key_smuggling();
    printf("qnx/buoy: all 4 Buoy coordinator & cross-Buoy ack test suites passed\n");
    return 0;
}
