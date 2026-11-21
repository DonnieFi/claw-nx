#if !defined(__QNX__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include <arpa/inet.h>
#include <assert.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "clawx_engine.h"
#include "hmac_sha256.h"
#include "outbox.h"

static const clawx_outbox_signer_t TEST_QNX = {
    "qnx.orchestrator",
    "test-qnx-orchestrator",
    "test-only-fixture-key-qnx-orchestrator-not-a-secret"
};

static void make_temp_dir(char *buf, size_t cap) {
    snprintf(buf, cap, "/tmp/clawx-outbox-test-%ld-%d", (long)getpid(), rand() % 100000);
    assert(mkdir(buf, 0700) == 0);
}

static void remove_temp_dir(const char *dir) {
    char p[320];
    snprintf(p, sizeof(p), "%s/state.bin", dir);
    (void)unlink(p);
    snprintf(p, sizeof(p), "%s/state.bin.tmp", dir);
    (void)unlink(p);
    snprintf(p, sizeof(p), "%s/outbox.bin", dir);
    (void)unlink(p);
    snprintf(p, sizeof(p), "%s/outbox.bin.tmp", dir);
    (void)unlink(p);
    (void)rmdir(dir);
}

static void test_restart_during_warning_and_crc_corruption(void) {
    char dir[128];
    clawx_outbox_t ob1, ob2;
    clawx_engine_t eng1, eng2;
    clawx_lifecycle_checkpoint_t cp;
    uint64_t seq = 0;

    make_temp_dir(dir, sizeof(dir));
    clawx_engine_init(&eng1, NULL);
    eng1.event_id = 3;
    eng1.revision = 2;
    eng1.state = CLAWX_STATE_WARNING_1;
    eng1.classification = CLAWX_CLASS_ROOM_INCIDENT;
    eng1.acked = true;

    clawx_outbox_init(&ob1, dir, "qnx-boot-001", 0);

    /* Enqueue is distinct from durability acknowledgement. */
    assert(clawx_outbox_enqueue(&ob1, 3, 2, false, "{\"kind\":\"ack_event\"}", 20, &seq) == CLAWX_OUTBOX_OK);
    assert(seq == 1);
    assert(ob1.enqueued_seq == 1);
    assert(ob1.durable_seq == 0);
    assert(!ob1.entries[0].durable);

    /* Sync advances durable_seq ONLY after atomic fsync + rename. */
    assert(clawx_outbox_sync_disk(&ob1, &eng1) == CLAWX_OUTBOX_OK);
    assert(ob1.durable_seq == 1);
    assert(ob1.entries[0].durable);

    /* Simulate reboot/restart: fresh engine + fresh outbox reload durable state cleanly. */
    clawx_engine_init(&eng2, NULL);
    clawx_outbox_init(&ob2, dir, "qnx-boot-002", 0);
    assert(clawx_outbox_load(&ob2, &eng2, &cp) == CLAWX_OUTBOX_OK);
    assert(eng2.event_id == 3 && eng2.revision == 2);
    assert(eng2.state == CLAWX_STATE_WARNING_1 && eng2.classification == CLAWX_CLASS_ROOM_INCIDENT);
    assert(eng2.acked);
    assert(ob2.count == 1 && ob2.entries[0].seq == 1 && ob2.entries[0].durable);
    assert(ob2.next_seq == 2);

    /* Corrupt 1 byte in state.bin -> CRC check detects corruption cleanly. */
    {
        char sp[256];
        int fd;
        uint8_t byte = 0xff;
        snprintf(sp, sizeof(sp), "%s/state.bin", dir);
        fd = open(sp, O_RDWR);
        assert(fd >= 0);
        assert(lseek(fd, 24, SEEK_SET) == 24);
        assert(write(fd, &byte, 1) == 1);
        close(fd);
        assert(clawx_outbox_load(&ob2, &eng2, &cp) == CLAWX_OUTBOX_ERR_CORRUPT);
    }

    remove_temp_dir(dir);
}

static void test_overload_and_storage_full_preserves_urgent_alerts(void) {
    char dir[128];
    clawx_outbox_t ob;
    clawx_engine_t eng;
    size_t i;
    char msg[128];

    make_temp_dir(dir, sizeof(dir));
    clawx_engine_init(&eng, NULL);
    /* Tight disk cap forces storage-full shedding on sync. */
    clawx_outbox_init(&ob, dir, "qnx-boot-full", 2048);

    /* Enqueue 5 non-urgent telemetry items + 1 urgent alert. */
    for (i = 0; i < 5; ++i) {
        snprintf(msg, sizeof(msg), "{\"kind\":\"sensor_observation\",\"seq\":%zu,\"pad\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}", i + 1);
        assert(clawx_outbox_enqueue(&ob, 0, 1, false, msg, strlen(msg), NULL) == CLAWX_OUTBOX_OK);
    }
    assert(clawx_outbox_enqueue(&ob, 1, 2, true, "{\"kind\":\"actuator_command\",\"urgent\":true}", 41, NULL) == CLAWX_OUTBOX_OK);

    /* Fill past CLAWX_OUTBOX_MAX_ENTRIES -> drops non-urgent first, keeps urgent alert! */
    for (i = 0; i < CLAWX_OUTBOX_MAX_ENTRIES + 2; ++i) {
        (void)clawx_outbox_enqueue(&ob, 0, 1, false, "{\"kind\":\"sensor_observation\"}", 29, NULL);
    }
    assert(ob.count == CLAWX_OUTBOX_MAX_ENTRIES);
    assert(ob.dropped_non_urgent > 0);
    assert(ob.dropped_urgent == 0);

    /* Disk cap sync sheds non-urgent entries cleanly without blocking or dropping urgent alert. */
    assert(clawx_outbox_sync_disk(&ob, &eng) == CLAWX_OUTBOX_OK);
    assert(ob.storage_full_errors > 0);
    assert(ob.dropped_urgent == 0);
    {
        bool found_urgent = false;
        for (i = 0; i < ob.count; ++i) {
            if (ob.entries[i].urgent && ob.entries[i].event_id == 1) {
                found_urgent = true;
            }
        }
        assert(found_urgent);
    }

    remove_temp_dir(dir);
}

typedef struct {
    int      listen_fd;
    uint16_t port;
    int      expected_reqs;
    int      received_reqs;
    char     reqs[8][CLAWX_OUTBOX_MAX_MSG_BYTES + 1];
} mock_adapter_t;

static void *mock_adapter_thread(void *arg) {
    mock_adapter_t *srv = (mock_adapter_t *)arg;
    while (srv->received_reqs < srv->expected_reqs) {
        int cfd = accept(srv->listen_fd, NULL, NULL);
        char buf[CLAWX_OUTBOX_MAX_MSG_BYTES + 512];
        ssize_t n;
        const char *body;
        const char *ok_resp = "HTTP/1.1 200 OK\r\nContent-Length: 15\r\nConnection: close\r\n\r\n{\"status\":\"ok\"}";

        if (cfd < 0) {
            break;
        }
        memset(buf, 0, sizeof(buf));
        n = recv(cfd, buf, sizeof(buf) - 1, 0);
        if (n > 0) {
            body = strstr(buf, "\r\n\r\n");
            if (body) {
                snprintf(srv->reqs[srv->received_reqs], sizeof(srv->reqs[0]), "%s", body + 4);
            }
        }
        srv->received_reqs += 1;
        (void)send(cfd, ok_resp, strlen(ok_resp), 0);
        close(cfd);
    }
    return NULL;
}

static void test_reconnect_snapshot_and_obsolete_urgent_suppression(void) {
    mock_adapter_t srv;
    pthread_t tid;
    struct sockaddr_in addr;
    socklen_t len = sizeof(addr);
    int one = 1;
    char dir[128];
    clawx_outbox_t ob;
    clawx_engine_t eng;
    size_t delivered = 0;

    make_temp_dir(dir, sizeof(dir));
    clawx_engine_init(&eng, NULL);
    eng.indoor.seen = true;
    eng.indoor.fresh = true;
    eng.indoor.temp_mc = 24200;
    eng.indoor.observed_ms = 59000;
    eng.indoor.freshness_ttl_ms = 30000;
    eng.event_id = 1;
    eng.revision = 3;
    eng.state = CLAWX_STATE_NORMAL; /* Recovered while adapter was offline! */
    eng.classification = CLAWX_CLASS_NONE;

    clawx_outbox_init(&ob, dir, "qnx-boot-001", 0);
    /* Queued during outage: 1 obsolete urgent escalation (event 1) + 1 normal recovery observation. */
    assert(clawx_outbox_enqueue(&ob, 1, 2, true, "{\"kind\":\"actuator_command\",\"action\":\"escalate_urgent\"}", 54, NULL) == CLAWX_OUTBOX_OK);
    assert(clawx_outbox_enqueue(&ob, 1, 3, false, "{\"kind\":\"sensor_observation\",\"temp_c\":24.2}", 42, NULL) == CLAWX_OUTBOX_OK);

    /* Start mock OpenClaw adapter expecting ONLY 2 POSTs: 1 state_snapshot + 1 non-urgent observation
     * (the obsolete urgent escalation MUST be suppressed!). */
    memset(&srv, 0, sizeof(srv));
    srv.expected_reqs = 2;
    srv.listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(srv.listen_fd >= 0);
    (void)setsockopt(srv.listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(0);
    assert(inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr) == 1);
    assert(bind(srv.listen_fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    assert(listen(srv.listen_fd, 4) == 0);
    assert(getsockname(srv.listen_fd, (struct sockaddr *)&addr, &len) == 0);
    srv.port = ntohs(addr.sin_port);
    assert(pthread_create(&tid, NULL, mock_adapter_thread, &srv) == 0);

    assert(clawx_outbox_flush_http(
               &ob,
               &TEST_QNX,
               &eng,
               "127.0.0.1",
               srv.port,
               "room.office.dht11",
               "outdoor.halifax.robieandnorth",
               60000,
               "2026-11-21T10:30:00Z",
               500,
               &delivered) == CLAWX_OUTBOX_OK);

    (void)pthread_join(tid, NULL);
    close(srv.listen_fd);

    assert(delivered == 2);
    assert(ob.count == 0);
    assert(ob.suppressed_obsolete_count == 1);
    assert(ob.delivered_seq == 2);
    assert(strstr(srv.reqs[0], "\"kind\":\"state_snapshot\"") != NULL);
    assert(strstr(srv.reqs[0], "\"suppress_obsolete_urgent\":true") != NULL);
    assert(strstr(srv.reqs[1], "\"kind\":\"sensor_observation\"") != NULL);

    remove_temp_dir(dir);
}

int main(void) {
    test_restart_during_warning_and_crc_corruption();
    test_overload_and_storage_full_preserves_urgent_alerts();
    test_reconnect_snapshot_and_obsolete_urgent_suppression();
    printf("qnx/outbox: all 3 durable outbox & reconciliation test suites passed\n");
    return 0;
}
