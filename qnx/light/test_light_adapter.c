#if !defined(__QNX__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include <arpa/inet.h>
#include <assert.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "clawx_engine.h"
#include "hmac_sha256.h"
#include "light_adapter.h"

typedef enum {
    MOCK_OK_HA = 0,
    MOCK_OK_HUE = 1,
    MOCK_HUE_ERROR = 2,
    MOCK_STALL = 3,
    MOCK_FAIL_ONCE_THEN_OK = 4,
    MOCK_KEEPALIVE_CL = 5
} mock_mode_t;

typedef struct {
    int         listen_fd;
    uint16_t    port;
    mock_mode_t mode;
    int         expected_conns;
    int         handled_conns;
    char        last_req[1024];
} mock_server_t;

static void *mock_server_thread(void *arg) {
    mock_server_t *srv = (mock_server_t *)arg;
    while (srv->handled_conns < srv->expected_conns) {
        int cfd = accept(srv->listen_fd, NULL, NULL);
        char buf[1024];
        ssize_t n;
        const char *resp = NULL;

        if (cfd < 0) {
            break;
        }
        srv->handled_conns += 1;
        memset(buf, 0, sizeof(buf));
        n = recv(cfd, buf, sizeof(buf) - 1, 0);
        if (n > 0) {
            snprintf(srv->last_req, sizeof(srv->last_req), "%s", buf);
        }

        if (srv->mode == MOCK_STALL) {
            struct timespec ts;
            ts.tv_sec = 0;
            ts.tv_nsec = 450000000L;
            (void)nanosleep(&ts, NULL);
            close(cfd);
            continue;
        } else if (srv->mode == MOCK_OK_HA) {
            resp = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 2\r\nConnection: close\r\n\r\n[]";
        } else if (srv->mode == MOCK_OK_HUE) {
            resp = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 31\r\nConnection: close\r\n\r\n[{\"success\":{\"/lights/3/on\":1}}]";
        } else if (srv->mode == MOCK_HUE_ERROR) {
            resp = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 43\r\nConnection: close\r\n\r\n[{\"error\" :{\"type\":1,\"description\":\"unauth\"}}]";
        } else if (srv->mode == MOCK_FAIL_ONCE_THEN_OK) {
            if (srv->handled_conns == 1) {
                resp = "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            } else {
                resp = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 2\r\nConnection: close\r\n\r\n[]";
            }
        } else if (srv->mode == MOCK_KEEPALIVE_CL) {
            struct timespec ts;
            resp = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 2\r\nConnection: keep-alive\r\n\r\n[]";
            (void)send(cfd, resp, strlen(resp), 0);
            ts.tv_sec = 0;
            ts.tv_nsec = 400000000L;
            (void)nanosleep(&ts, NULL);
            close(cfd);
            continue;
        }
        if (resp) {
            (void)send(cfd, resp, strlen(resp), 0);
        }
        close(cfd);
    }
    return NULL;
}

static void start_mock(mock_server_t *srv, pthread_t *tid, mock_mode_t mode, int expected_conns) {
    struct sockaddr_in addr;
    socklen_t len = sizeof(addr);
    int one = 1;

    memset(srv, 0, sizeof(*srv));
    srv->mode = mode;
    srv->expected_conns = expected_conns;
    srv->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(srv->listen_fd >= 0);
    (void)setsockopt(srv->listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(0);
    assert(inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) == 1);
    assert(bind(srv->listen_fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    assert(listen(srv->listen_fd, 4) == 0);
    assert(getsockname(srv->listen_fd, (struct sockaddr *)&addr, &len) == 0);
    srv->port = ntohs(addr.sin_port);

    assert(pthread_create(tid, NULL, mock_server_thread, srv) == 0);
}

static void stop_mock(mock_server_t *srv, pthread_t tid) {
    (void)pthread_join(tid, NULL);
    close(srv->listen_fd);
}

static clawx_light_config_t base_cfg(clawx_light_backend_t backend, uint16_t port) {
    clawx_light_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.backend = backend;
    cfg.host_ip = "127.0.0.1";
    cfg.port = port;
    cfg.target_id = (backend == CLAWX_LIGHT_BACKEND_HUE) ? "3" : "light.penny_lamp";
    cfg.auth_token = "local-test-token-do-not-leak";
    cfg.timeout_ms = 250;
    cfg.max_retries = 1;
    cfg.backoff_ms = 20;
    cfg.peer_id = "light.office.1";
    cfg.key_id = "test-light-office";
    cfg.hmac_secret = "test-only-fixture-key-light-office-not-a-secret";
    return cfg;
}

static void test_ha_local_pennys_lamp_lifecycle(void) {
    mock_server_t srv;
    pthread_t tid;
    clawx_light_config_t cfg;
    clawx_light_state_t st;
    clawx_light_result_t res;
    clawx_action_t act;
    char receipt[CLAWX_LIGHT_MAX_MSG_BYTES + 1];

    start_mock(&srv, &tid, MOCK_OK_HA, 3);
    cfg = base_cfg(CLAWX_LIGHT_BACKEND_HA_LOCAL, srv.port);
    clawx_light_state_init(&st);

    /* 1. Room incident escalation -> red-orange turn_on on light.penny_lamp */
    memset(&act, 0, sizeof(act));
    act.kind = CLAWX_ACT_LOCAL_ACTUATOR;
    act.state = CLAWX_STATE_WARNING_1_ESCALATED;
    act.classification = CLAWX_CLASS_ROOM_INCIDENT;
    act.event_id = 1;
    act.revision = 2;
    assert(clawx_light_apply_action(
               &cfg, &st, &act, "cmd-ev1-rev2-light", 40000, "2026-11-21T10:00:00Z",
               &res, receipt, sizeof(receipt)) == CLAWX_LIGHT_OK);
    assert(st.online && st.total_applied == 1);
    assert(strcmp(res.stage, "applied") == 0);
    assert(strstr(srv.last_req, "POST /api/services/light/turn_on HTTP/1.1") != NULL);
    assert(strstr(srv.last_req, "light.penny_lamp") != NULL);
    assert(strstr(srv.last_req, "[255,64,16]") != NULL);
    assert(strstr(receipt, "\"stage\":\"applied\"") != NULL);
    assert(strstr(receipt, "\"reason\":\"light_room_incident\"") != NULL);
    /* Token & HMAC secret must never leak into receipts. */
    assert(strstr(receipt, cfg.auth_token) == NULL);
    assert(strstr(receipt, cfg.hmac_secret) == NULL);

    /* 2. Weather heat -> distinct amber color */
    act.classification = CLAWX_CLASS_WEATHER;
    act.revision = 3;
    assert(clawx_light_apply_action(
               &cfg, &st, &act, "cmd-ev1-rev3-light", 41000, "2026-11-21T10:00:01Z",
               &res, receipt, sizeof(receipt)) == CLAWX_LIGHT_OK);
    assert(strstr(srv.last_req, "[255,190,40]") != NULL);
    assert(strstr(receipt, "\"reason\":\"light_weather_amber\"") != NULL);

    /* 3. Recovery -> turn_off */
    act.state = CLAWX_STATE_NORMAL;
    act.classification = CLAWX_CLASS_NONE;
    act.revision = 4;
    assert(clawx_light_apply_action(
               &cfg, &st, &act, "cmd-ev1-rev4-light", 50000, "2026-11-21T10:00:10Z",
               &res, receipt, sizeof(receipt)) == CLAWX_LIGHT_OK);
    assert(strstr(srv.last_req, "POST /api/services/light/turn_off HTTP/1.1") != NULL);
    assert(st.total_applied == 3);

    stop_mock(&srv, tid);
}

static void test_hue_success_and_api_error_rejection(void) {
    mock_server_t srv;
    pthread_t tid;
    clawx_light_config_t cfg;
    clawx_light_state_t st;
    clawx_light_result_t res;
    clawx_action_t act;
    char receipt[CLAWX_LIGHT_MAX_MSG_BYTES + 1];

    /* Success */
    start_mock(&srv, &tid, MOCK_OK_HUE, 1);
    cfg = base_cfg(CLAWX_LIGHT_BACKEND_HUE, srv.port);
    clawx_light_state_init(&st);
    memset(&act, 0, sizeof(act));
    act.kind = CLAWX_ACT_LOCAL_ACTUATOR;
    act.state = CLAWX_STATE_WARNING_2;
    act.urgent = true;
    act.event_id = 2;
    act.revision = 1;
    assert(clawx_light_apply_action(
               &cfg, &st, &act, "cmd-ev2-rev1-hue", 60000, "2026-11-21T10:01:00Z",
               &res, receipt, sizeof(receipt)) == CLAWX_LIGHT_OK);
    assert(strstr(srv.last_req, "PUT /api/local-test-token-do-not-leak/lights/3/state HTTP/1.1") != NULL);
    assert(strstr(srv.last_req, "\"alert\":\"lselect\"") != NULL);
    assert(strcmp(res.stage, "applied") == 0);
    stop_mock(&srv, tid);

    /* HTTP 200 containing Hue {"error":...} must reject without retrying */
    start_mock(&srv, &tid, MOCK_HUE_ERROR, 1);
    cfg = base_cfg(CLAWX_LIGHT_BACKEND_HUE, srv.port);
    assert(clawx_light_apply_action(
               &cfg, &st, &act, "cmd-ev2-rev2-hue", 61000, "2026-11-21T10:01:01Z",
               &res, receipt, sizeof(receipt)) == CLAWX_LIGHT_ERR_API);
    assert(res.attempts == 1);
    assert(!st.online && st.total_rejected == 1);
    assert(strcmp(res.stage, "rejected") == 0);
    assert(strcmp(res.reason, "hue_api_error") == 0);
    assert(strstr(receipt, "\"stage\":\"rejected\"") != NULL);
    stop_mock(&srv, tid);
}

static void test_bounded_timeout_and_retry_recovery_and_injection_guard(void) {
    mock_server_t srv;
    pthread_t tid;
    clawx_light_config_t cfg;
    clawx_light_state_t st;
    clawx_light_result_t res;
    clawx_action_t act;
    char receipt[CLAWX_LIGHT_MAX_MSG_BYTES + 1];

    memset(&act, 0, sizeof(act));
    act.kind = CLAWX_ACT_LOCAL_ACTUATOR;
    act.state = CLAWX_STATE_WARNING_1_ESCALATED;
    act.classification = CLAWX_CLASS_ROOM_INCIDENT;
    act.event_id = 3;
    act.revision = 1;

    /* 1. Stalled server times out strictly within bounded timeout */
    start_mock(&srv, &tid, MOCK_STALL, 1);
    cfg = base_cfg(CLAWX_LIGHT_BACKEND_HA_LOCAL, srv.port);
    cfg.timeout_ms = 150;
    cfg.max_retries = 0;
    clawx_light_state_init(&st);
    assert(clawx_light_apply_action(
               &cfg, &st, &act, "cmd-ev3-rev1-stall", 70000, "2026-11-21T10:02:00Z",
               &res, receipt, sizeof(receipt)) == CLAWX_LIGHT_ERR_TIMEOUT);
    assert(!st.online && st.consecutive_failures == 1);
    assert(strcmp(res.stage, "rejected") == 0 && strcmp(res.reason, "bridge_timeout") == 0);
    stop_mock(&srv, tid);

    /* 2. Transient 503 followed by 200 succeeds on retry 2 */
    start_mock(&srv, &tid, MOCK_FAIL_ONCE_THEN_OK, 2);
    cfg = base_cfg(CLAWX_LIGHT_BACKEND_HA_LOCAL, srv.port);
    cfg.max_retries = 2;
    assert(clawx_light_apply_action(
               &cfg, &st, &act, "cmd-ev3-rev2-retry", 71000, "2026-11-21T10:02:01Z",
               &res, receipt, sizeof(receipt)) == CLAWX_LIGHT_OK);
    assert(res.attempts == 2 && st.online && st.consecutive_failures == 0);
    stop_mock(&srv, tid);

    /* 3. Keep-alive server with Content-Length completes immediately without waiting for timeout_ms */
    {
        struct timespec t0, t1;
        uint64_t elapsed_ms;
        start_mock(&srv, &tid, MOCK_KEEPALIVE_CL, 1);
        cfg = base_cfg(CLAWX_LIGHT_BACKEND_HA_LOCAL, srv.port);
        cfg.timeout_ms = 500;
        cfg.max_retries = 0;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        assert(clawx_light_apply_action(
                   &cfg, &st, &act, "cmd-ev3-rev2b-ka", 71500, "2026-11-21T10:02:01Z",
                   &res, receipt, sizeof(receipt)) == CLAWX_LIGHT_OK);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        elapsed_ms = (uint64_t)(t1.tv_sec - t0.tv_sec) * 1000ULL +
                     (uint64_t)((t1.tv_nsec - t0.tv_nsec) / 1000000L);
        assert(elapsed_ms < 250ULL);
        stop_mock(&srv, tid);
    }

    /* 4. CR/LF header injection, invalid IP, and oversized target rejected upfront with res populated */
    {
        uint32_t rej_before = st.total_rejected;
        char huge_target[300];
        memset(huge_target, 'a', sizeof(huge_target) - 1);
        huge_target[sizeof(huge_target) - 1] = '\0';

        cfg = base_cfg(CLAWX_LIGHT_BACKEND_HA_LOCAL, 8123);
        cfg.auth_token = "bad\r\nX-Injected: 1";
        assert(clawx_light_apply_action(
                   &cfg, &st, &act, "cmd-ev3-rev3-inj", 72000, "2026-11-21T10:02:02Z",
                   &res, receipt, sizeof(receipt)) == CLAWX_LIGHT_ERR_CONFIG);
        assert(strcmp(res.stage, "rejected") == 0 && strcmp(res.reason, "invalid_config") == 0);

        cfg = base_cfg(CLAWX_LIGHT_BACKEND_HA_LOCAL, 8123);
        cfg.host_ip = "not.an.ip.addr";
        assert(clawx_light_apply_action(
                   &cfg, &st, &act, "cmd-ev3-rev4-ip", 72100, "2026-11-21T10:02:02Z",
                   &res, receipt, sizeof(receipt)) == CLAWX_LIGHT_ERR_CONFIG);
        assert(res.attempts == 0 && strcmp(res.reason, "invalid_config") == 0);

        cfg = base_cfg(CLAWX_LIGHT_BACKEND_HA_LOCAL, 8123);
        cfg.target_id = huge_target;
        assert(clawx_light_apply_action(
                   &cfg, &st, &act, "cmd-ev3-rev5-big", 72200, "2026-11-21T10:02:02Z",
                   &res, receipt, sizeof(receipt)) == CLAWX_LIGHT_ERR_CONFIG);
        assert(strcmp(res.stage, "rejected") == 0 && strcmp(res.reason, "invalid_config") == 0);
        assert(st.total_rejected == rej_before + 3U);
    }
}

int main(void) {
    test_ha_local_pennys_lamp_lifecycle();
    test_hue_success_and_api_error_rejection();
    test_bounded_timeout_and_retry_recovery_and_injection_guard();
    printf("qnx/light: all 3 local LAN light actuator test suites passed\n");
    return 0;
}
