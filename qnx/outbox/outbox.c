#if !defined(__QNX__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "outbox.h"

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
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "hmac_sha256.h"

#define CLAWX_STATE_MAGIC   0x434C5853U /* "CLXS" */
#define CLAWX_OUTBOX_MAGIC  0x434C584FU /* "CLXO" */
#define CLAWX_FORMAT_VER    1U

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t crc32;
    uint32_t reserved;
    clawx_lifecycle_checkpoint_t cp;
} disk_checkpoint_t;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t crc32;
    uint32_t entry_count;
    uint64_t next_seq;
    uint64_t durable_seq;
    uint64_t delivered_seq;
    uint64_t snapshot_seq;
} disk_outbox_hdr_t;

typedef struct {
    uint64_t seq;
    uint32_t event_id;
    uint32_t revision;
    uint8_t  urgent;
    uint8_t  obsolete_suppressed;
    uint16_t payload_len;
} disk_outbox_item_hdr_t;

static uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t len) {
    size_t i;
    int b;
    crc = ~crc;
    for (i = 0; i < len; ++i) {
        crc ^= (uint32_t)data[i];
        for (b = 0; b < 8; ++b) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1U);
            crc = (crc >> 1) ^ (0xEDB88320U & mask);
        }
    }
    return ~crc;
}

static uint64_t mono_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return ((uint64_t)ts.tv_sec * 1000ULL) + ((uint64_t)ts.tv_nsec / 1000000ULL);
}

static bool is_safe_json_token(const char *s) {
    if (!s || s[0] == '\0') {
        return false;
    }
    while (*s != '\0') {
        unsigned char c = (unsigned char)*s++;
        if (c < 0x20 || c == '"' || c == '\\') {
            return false;
        }
    }
    return true;
}

static const char *state_str(clawx_state_t st) {
    switch (st) {
    case CLAWX_STATE_NORMAL:              return "normal";
    case CLAWX_STATE_UNAVAILABLE:         return "unavailable";
    case CLAWX_STATE_WARNING_1:           return "warning_1";
    case CLAWX_STATE_WARNING_1_ESCALATED: return "warning_1_escalated";
    case CLAWX_STATE_WARNING_2:           return "warning_2";
    default:                              return "normal";
    }
}

static const char *class_str(clawx_classification_t cls) {
    switch (cls) {
    case CLAWX_CLASS_ROOM_INCIDENT: return "room_incident";
    case CLAWX_CLASS_WEATHER:       return "weather";
    case CLAWX_CLASS_UNKNOWN:       return "unknown";
    case CLAWX_CLASS_NONE:
    default:                        return "none";
    }
}

static void format_temp_mc(char *buf, size_t cap, int32_t temp_mc) {
    int64_t abs_mc = (temp_mc < 0) ? -(int64_t)temp_mc : (int64_t)temp_mc;
    int64_t tenths = (abs_mc + 50) / 100;
    if ((tenths % 10) == 0) {
        snprintf(buf, cap, "%s%" PRId64, (temp_mc < 0 && tenths > 0) ? "-" : "", tenths / 10);
    } else {
        snprintf(buf, cap, "%s%" PRId64 ".%" PRId64, (temp_mc < 0) ? "-" : "", tenths / 10, tenths % 10);
    }
}

static bool write_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t written = 0;
    while (written < len) {
        ssize_t n = write(fd, p + written, len - written);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        written += (size_t)n;
    }
    return true;
}

static bool read_all(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < len) {
        ssize_t n = read(fd, p + got, len - got);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        got += (size_t)n;
    }
    return true;
}

static void sync_dir_best_effort(const char *dir_path) {
    int dfd = open(dir_path, O_RDONLY);
    if (dfd >= 0) {
        (void)fsync(dfd);
        close(dfd);
    }
}

static clawx_outbox_status_t atomic_write_file(
    const char *dir_path,
    const char *final_path,
    const char *tmp_path,
    const uint8_t *data,
    size_t len
) {
    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        return (errno == ENOSPC) ? CLAWX_OUTBOX_ERR_FULL : CLAWX_OUTBOX_ERR_IO;
    }
    if (!write_all(fd, data, len) || fsync(fd) != 0) {
        int err = errno;
        close(fd);
        (void)unlink(tmp_path);
        return (err == ENOSPC) ? CLAWX_OUTBOX_ERR_FULL : CLAWX_OUTBOX_ERR_IO;
    }
    if (close(fd) != 0) {
        (void)unlink(tmp_path);
        return CLAWX_OUTBOX_ERR_IO;
    }
    if (rename(tmp_path, final_path) != 0) {
        (void)unlink(tmp_path);
        return CLAWX_OUTBOX_ERR_IO;
    }
    sync_dir_best_effort(dir_path);
    return CLAWX_OUTBOX_OK;
}

void clawx_outbox_init(
    clawx_outbox_t *ob,
    const char *storage_dir,
    const char *qnx_boot_id,
    size_t max_disk_bytes
) {
    if (!ob) {
        return;
    }
    memset(ob, 0, sizeof(*ob));
    if (storage_dir) {
        snprintf(ob->storage_dir, sizeof(ob->storage_dir), "%s", storage_dir);
    }
    if (qnx_boot_id && qnx_boot_id[0] != '\0') {
        snprintf(ob->qnx_boot_id, sizeof(ob->qnx_boot_id), "%s", qnx_boot_id);
    } else {
        snprintf(ob->qnx_boot_id, sizeof(ob->qnx_boot_id), "qnx-boot-001");
    }
    ob->max_disk_bytes = (max_disk_bytes > 0) ? max_disk_bytes : CLAWX_OUTBOX_DEFAULT_MAX_DISK_BYTES;
    ob->next_seq = 1;
    ob->need_reconnect_snapshot = true;
}

clawx_outbox_status_t clawx_outbox_load(
    clawx_outbox_t *ob,
    clawx_engine_t *eng,
    clawx_lifecycle_checkpoint_t *cp_out
) {
    char state_path[300];
    char outbox_path[300];
    int fd;

    if (!ob || ob->storage_dir[0] == '\0') {
        return CLAWX_OUTBOX_ERR_ARG;
    }

    snprintf(state_path, sizeof(state_path), "%s/state.bin", ob->storage_dir);
    snprintf(outbox_path, sizeof(outbox_path), "%s/outbox.bin", ob->storage_dir);

    fd = open(state_path, O_RDONLY);
    if (fd >= 0) {
        disk_checkpoint_t disk_cp;
        uint32_t expected_crc;
        bool ok = read_all(fd, &disk_cp, sizeof(disk_cp));
        close(fd);
        if (!ok || disk_cp.magic != CLAWX_STATE_MAGIC || disk_cp.version != CLAWX_FORMAT_VER) {
            return CLAWX_OUTBOX_ERR_CORRUPT;
        }
        expected_crc = crc32_update(0U, (const uint8_t *)&disk_cp.cp, sizeof(disk_cp.cp));
        if (expected_crc != disk_cp.crc32) {
            return CLAWX_OUTBOX_ERR_CORRUPT;
        }
        if (disk_cp.cp.snapshot_seq > ob->snapshot_seq) {
            ob->snapshot_seq = disk_cp.cp.snapshot_seq;
        }
        if (disk_cp.cp.outbox_watermark >= ob->next_seq) {
            ob->next_seq = disk_cp.cp.outbox_watermark + 1;
        }
        if (eng) {
            eng->event_id = disk_cp.cp.event_id;
            eng->revision = disk_cp.cp.revision;
            eng->state = disk_cp.cp.state;
            eng->classification = disk_cp.cp.classification;
            eng->acked = disk_cp.cp.acked;
            eng->escalated = disk_cp.cp.escalated;
        }
        if (cp_out) {
            *cp_out = disk_cp.cp;
        }
    }

    fd = open(outbox_path, O_RDONLY);
    if (fd >= 0) {
        disk_outbox_hdr_t hdr;
        uint32_t running_crc = 0U;
        size_t i;

        if (!read_all(fd, &hdr, sizeof(hdr)) ||
            hdr.magic != CLAWX_OUTBOX_MAGIC ||
            hdr.version != CLAWX_FORMAT_VER ||
            hdr.entry_count > CLAWX_OUTBOX_MAX_ENTRIES) {
            close(fd);
            return CLAWX_OUTBOX_ERR_CORRUPT;
        }

        ob->count = 0;
        for (i = 0; i < hdr.entry_count; ++i) {
            disk_outbox_item_hdr_t ih;
            clawx_outbox_entry_t *e = &ob->entries[i];

            if (!read_all(fd, &ih, sizeof(ih)) || ih.payload_len > CLAWX_OUTBOX_MAX_MSG_BYTES) {
                close(fd);
                ob->count = 0;
                return CLAWX_OUTBOX_ERR_CORRUPT;
            }
            memset(e, 0, sizeof(*e));
            if (ih.payload_len > 0 && !read_all(fd, e->payload, ih.payload_len)) {
                close(fd);
                ob->count = 0;
                return CLAWX_OUTBOX_ERR_CORRUPT;
            }
            e->payload[ih.payload_len] = '\0';
            running_crc = crc32_update(running_crc, (const uint8_t *)&ih, sizeof(ih));
            running_crc = crc32_update(running_crc, (const uint8_t *)e->payload, ih.payload_len);

            e->seq = ih.seq;
            e->event_id = ih.event_id;
            e->revision = ih.revision;
            e->urgent = (ih.urgent != 0);
            e->obsolete_suppressed = (ih.obsolete_suppressed != 0);
            e->durable = true;
            e->delivered = false;
            e->payload_len = ih.payload_len;
            ob->count++;
        }
        close(fd);
        if (running_crc != hdr.crc32) {
            ob->count = 0;
            return CLAWX_OUTBOX_ERR_CORRUPT;
        }
        if (hdr.next_seq > ob->next_seq) {
            ob->next_seq = hdr.next_seq;
        }
        ob->durable_seq = hdr.durable_seq;
        ob->enqueued_seq = hdr.durable_seq;
        ob->delivered_seq = hdr.delivered_seq;
        if (hdr.snapshot_seq > ob->snapshot_seq) {
            ob->snapshot_seq = hdr.snapshot_seq;
        }
    }

    ob->need_reconnect_snapshot = true;
    return CLAWX_OUTBOX_OK;
}

static void drop_entry_at(clawx_outbox_t *ob, size_t idx) {
    if (idx >= ob->count) {
        return;
    }
    if (ob->entries[idx].urgent) {
        ob->dropped_urgent += 1;
    } else {
        ob->dropped_non_urgent += 1;
    }
    if (idx + 1 < ob->count) {
        memmove(
            &ob->entries[idx],
            &ob->entries[idx + 1],
            (ob->count - idx - 1) * sizeof(ob->entries[0])
        );
    }
    ob->count--;
}

static size_t pick_eviction_victim(const clawx_outbox_t *ob) {
    size_t i;
    /* Overload policy: drop oldest non-urgent telemetry first, preserving active alerts. */
    for (i = 0; i < ob->count; ++i) {
        if (!ob->entries[i].urgent) {
            return i;
        }
    }
    return 0;
}

clawx_outbox_status_t clawx_outbox_enqueue(
    clawx_outbox_t *ob,
    uint32_t event_id,
    uint32_t revision,
    bool urgent,
    const char *payload,
    size_t payload_len,
    uint64_t *assigned_seq_out
) {
    clawx_outbox_entry_t *slot;
    clawx_outbox_status_t ret = CLAWX_OUTBOX_OK;

    if (!ob || !payload || payload_len == 0 || payload_len > CLAWX_OUTBOX_MAX_MSG_BYTES) {
        return CLAWX_OUTBOX_ERR_ARG;
    }

    if (ob->count >= CLAWX_OUTBOX_MAX_ENTRIES) {
        drop_entry_at(ob, pick_eviction_victim(ob));
        ret = CLAWX_OUTBOX_ERR_FULL;
    }

    slot = &ob->entries[ob->count++];
    memset(slot, 0, sizeof(*slot));
    slot->seq = ob->next_seq++;
    slot->event_id = event_id;
    slot->revision = revision;
    slot->urgent = urgent;
    slot->obsolete_suppressed = false;
    slot->durable = false;
    slot->delivered = false;
    slot->payload_len = (uint16_t)payload_len;
    memcpy(slot->payload, payload, payload_len);
    slot->payload[payload_len] = '\0';

    ob->enqueued_seq = slot->seq;
    if (assigned_seq_out) {
        *assigned_seq_out = slot->seq;
    }
    return ret;
}

static size_t serialized_outbox_size(const clawx_outbox_t *ob) {
    size_t total = sizeof(disk_outbox_hdr_t);
    size_t i;
    for (i = 0; i < ob->count; ++i) {
        total += sizeof(disk_outbox_item_hdr_t) + ob->entries[i].payload_len;
    }
    return total;
}

clawx_outbox_status_t clawx_outbox_sync_disk(
    clawx_outbox_t *ob,
    const clawx_engine_t *eng
) {
    char state_path[300];
    char state_tmp[308];
    char outbox_path[300];
    char outbox_tmp[308];
    disk_checkpoint_t disk_cp;
    disk_outbox_hdr_t hdr;
    uint8_t *buf;
    size_t total_outbox_bytes;
    size_t off;
    size_t i;
    uint32_t running_crc = 0U;
    clawx_outbox_status_t st;

    if (!ob || !eng || ob->storage_dir[0] == '\0') {
        return CLAWX_OUTBOX_ERR_ARG;
    }

    /* Enforce bounded storage budget by shedding oldest non-urgent entries first. */
    while (ob->count > 0 &&
           (sizeof(disk_checkpoint_t) + serialized_outbox_size(ob)) > ob->max_disk_bytes) {
        drop_entry_at(ob, pick_eviction_victim(ob));
        ob->storage_full_errors += 1;
    }
    total_outbox_bytes = serialized_outbox_size(ob);
    if ((sizeof(disk_checkpoint_t) + total_outbox_bytes) > ob->max_disk_bytes) {
        ob->storage_full_errors += 1;
        return CLAWX_OUTBOX_ERR_FULL;
    }

    snprintf(state_path, sizeof(state_path), "%s/state.bin", ob->storage_dir);
    snprintf(state_tmp, sizeof(state_tmp), "%s/state.bin.tmp", ob->storage_dir);
    snprintf(outbox_path, sizeof(outbox_path), "%s/outbox.bin", ob->storage_dir);
    snprintf(outbox_tmp, sizeof(outbox_tmp), "%s/outbox.bin.tmp", ob->storage_dir);

    memset(&disk_cp, 0, sizeof(disk_cp));
    disk_cp.magic = CLAWX_STATE_MAGIC;
    disk_cp.version = CLAWX_FORMAT_VER;
    snprintf(disk_cp.cp.qnx_boot_id, sizeof(disk_cp.cp.qnx_boot_id), "%s", ob->qnx_boot_id);
    disk_cp.cp.event_id = eng->event_id;
    disk_cp.cp.revision = eng->revision;
    disk_cp.cp.state = eng->state;
    disk_cp.cp.classification = eng->classification;
    disk_cp.cp.acked = eng->acked;
    disk_cp.cp.escalated = eng->escalated;
    disk_cp.cp.outbox_watermark = ob->enqueued_seq;
    disk_cp.cp.snapshot_seq = ob->snapshot_seq;
    disk_cp.crc32 = crc32_update(0U, (const uint8_t *)&disk_cp.cp, sizeof(disk_cp.cp));

    st = atomic_write_file(ob->storage_dir, state_path, state_tmp, (const uint8_t *)&disk_cp, sizeof(disk_cp));
    if (st != CLAWX_OUTBOX_OK) {
        if (st == CLAWX_OUTBOX_ERR_FULL) {
            ob->storage_full_errors += 1;
        }
        return st;
    }

    buf = (uint8_t *)malloc(total_outbox_bytes);
    if (!buf) {
        return CLAWX_OUTBOX_ERR_IO;
    }

    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = CLAWX_OUTBOX_MAGIC;
    hdr.version = CLAWX_FORMAT_VER;
    hdr.entry_count = (uint32_t)ob->count;
    hdr.next_seq = ob->next_seq;
    hdr.durable_seq = ob->enqueued_seq;
    hdr.delivered_seq = ob->delivered_seq;
    hdr.snapshot_seq = ob->snapshot_seq;

    off = sizeof(hdr);
    for (i = 0; i < ob->count; ++i) {
        disk_outbox_item_hdr_t ih;
        const clawx_outbox_entry_t *e = &ob->entries[i];
        memset(&ih, 0, sizeof(ih));
        ih.seq = e->seq;
        ih.event_id = e->event_id;
        ih.revision = e->revision;
        ih.urgent = e->urgent ? 1U : 0U;
        ih.obsolete_suppressed = e->obsolete_suppressed ? 1U : 0U;
        ih.payload_len = e->payload_len;

        memcpy(buf + off, &ih, sizeof(ih));
        off += sizeof(ih);
        memcpy(buf + off, e->payload, e->payload_len);
        off += e->payload_len;

        running_crc = crc32_update(running_crc, (const uint8_t *)&ih, sizeof(ih));
        running_crc = crc32_update(running_crc, (const uint8_t *)e->payload, e->payload_len);
    }
    hdr.crc32 = running_crc;
    memcpy(buf, &hdr, sizeof(hdr));

    st = atomic_write_file(ob->storage_dir, outbox_path, outbox_tmp, buf, total_outbox_bytes);
    free(buf);
    if (st != CLAWX_OUTBOX_OK) {
        if (st == CLAWX_OUTBOX_ERR_FULL) {
            ob->storage_full_errors += 1;
        }
        return st;
    }

    /* Durability acknowledged ONLY after both checkpoint & outbox journal fsync+rename succeed. */
    ob->durable_seq = ob->enqueued_seq;
    for (i = 0; i < ob->count; ++i) {
        ob->entries[i].durable = true;
    }
    return CLAWX_OUTBOX_OK;
}

size_t clawx_outbox_suppress_obsolete(
    clawx_outbox_t *ob,
    uint32_t current_event_id,
    clawx_state_t current_state
) {
    size_t i;
    size_t newly_suppressed = 0;
    bool alert_active = (current_state == CLAWX_STATE_WARNING_1 ||
                         current_state == CLAWX_STATE_WARNING_1_ESCALATED ||
                         current_state == CLAWX_STATE_WARNING_2);

    if (!ob) {
        return 0;
    }
    for (i = 0; i < ob->count; ++i) {
        clawx_outbox_entry_t *e = &ob->entries[i];
        if (!e->urgent || e->obsolete_suppressed) {
            continue;
        }
        if (!alert_active || e->event_id < current_event_id) {
            e->obsolete_suppressed = true;
            ob->suppressed_obsolete_count += 1;
            newly_suppressed += 1;
        }
    }
    return newly_suppressed;
}

int clawx_outbox_format_snapshot(
    char *buf,
    size_t buf_cap,
    clawx_outbox_t *ob,
    const clawx_outbox_signer_t *signer,
    const clawx_engine_t *eng,
    const char *indoor_entity_id,
    const char *outdoor_entity_id,
    uint64_t now_mono_ms,
    const char *utc_iso
) {
    char unsigned_msg[CLAWX_OUTBOX_MAX_MSG_BYTES + 1];
    char mac_hex[CLAWX_SHA256_HEX_LEN + 1];
    char devices_json[384];
    char outdoor_json[256];
    char snap_id[64];
    char temp_str[24];
    uint64_t next_snap;
    int n_uns;
    int n_out;

    if (!buf || !ob || !signer || !eng || !is_safe_json_token(signer->peer_id) ||
        !is_safe_json_token(signer->key_id) || !signer->secret ||
        !is_safe_json_token(indoor_entity_id) || !is_safe_json_token(outdoor_entity_id) ||
        !is_safe_json_token(utc_iso)) {
        return -1;
    }

    if (eng->indoor.seen) {
        const char *fresh_s = eng->indoor.fresh ? "fresh" : "unavailable";
        format_temp_mc(temp_str, sizeof(temp_str), eng->indoor.temp_mc);
        snprintf(
            devices_json,
            sizeof(devices_json),
            "[{\"entity_id\":\"%s\",\"freshness\":\"%s\",\"last_observed_mono_ms\":%" PRIu64 ","
            "\"locality\":\"local_lan\",\"temp_c\":%s}]",
            indoor_entity_id,
            fresh_s,
            eng->indoor.observed_ms,
            temp_str
        );
    } else {
        snprintf(devices_json, sizeof(devices_json), "[]");
    }

    {
        clawx_outdoor_status_t ost = clawx_outdoor_status(eng, now_mono_ms);
        if (ost == CLAWX_OUTDOOR_MISSING) {
            snprintf(
                outdoor_json,
                sizeof(outdoor_json),
                "{\"entity_id\":\"%s\",\"locality\":\"wan\",\"status\":\"missing\"}",
                outdoor_entity_id
            );
        } else {
            const char *ost_s = (ost == CLAWX_OUTDOOR_FRESH) ? "fresh" : "stale";
            format_temp_mc(temp_str, sizeof(temp_str), eng->outdoor.temp_mc);
            snprintf(
                outdoor_json,
                sizeof(outdoor_json),
                "{\"entity_id\":\"%s\",\"last_observed_mono_ms\":%" PRIu64 ","
                "\"locality\":\"wan\",\"status\":\"%s\",\"temp_c\":%s}",
                outdoor_entity_id,
                eng->outdoor.observed_ms,
                ost_s,
                temp_str
            );
        }
    }

    next_snap = ob->snapshot_seq + 1;
    snprintf(snap_id, sizeof(snap_id), "snap-%s-%" PRIu64, ob->qnx_boot_id, next_snap);

    /* Strict ASCII key order matching protocol/v1 state_snapshot canonical JSON. */
    n_uns = snprintf(
        unsigned_msg,
        sizeof(unsigned_msg),
        "{\"active_incident\":{\"acked\":%s,\"classification\":\"%s\",\"event_id\":%" PRIu32 ","
        "\"revision\":%" PRIu32 ",\"state\":\"%s\"},"
        "\"auth\":{\"key_id\":\"%s\",\"scheme\":\"hmac-sha256\"},"
        "\"captured_mono_ms\":%" PRIu64 ",\"captured_utc\":\"%s\","
        "\"devices\":%s,\"kind\":\"state_snapshot\","
        "\"outbox_watermark\":%" PRIu64 ",\"outdoor_context\":%s,"
        "\"peer_id\":\"%s\",\"qnx_boot_id\":\"%s\",\"schema_version\":\"1.0.0\","
        "\"sent_mono_ms\":%" PRIu64 ",\"sent_utc\":\"%s\","
        "\"snapshot_id\":\"%s\",\"snapshot_seq\":%" PRIu64 ",\"suppress_obsolete_urgent\":true}",
        eng->acked ? "true" : "false",
        class_str(eng->classification),
        eng->event_id,
        eng->revision,
        state_str(eng->state),
        signer->key_id,
        now_mono_ms,
        utc_iso,
        devices_json,
        ob->enqueued_seq,
        outdoor_json,
        signer->peer_id,
        ob->qnx_boot_id,
        now_mono_ms,
        utc_iso,
        snap_id,
        next_snap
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
        "{\"active_incident\":{\"acked\":%s,\"classification\":\"%s\",\"event_id\":%" PRIu32 ","
        "\"revision\":%" PRIu32 ",\"state\":\"%s\"},"
        "\"auth\":{\"key_id\":\"%s\",\"mac\":\"%s\",\"scheme\":\"hmac-sha256\"},"
        "\"captured_mono_ms\":%" PRIu64 ",\"captured_utc\":\"%s\","
        "\"devices\":%s,\"kind\":\"state_snapshot\","
        "\"outbox_watermark\":%" PRIu64 ",\"outdoor_context\":%s,"
        "\"peer_id\":\"%s\",\"qnx_boot_id\":\"%s\",\"schema_version\":\"1.0.0\","
        "\"sent_mono_ms\":%" PRIu64 ",\"sent_utc\":\"%s\","
        "\"snapshot_id\":\"%s\",\"snapshot_seq\":%" PRIu64 ",\"suppress_obsolete_urgent\":true}",
        eng->acked ? "true" : "false",
        class_str(eng->classification),
        eng->event_id,
        eng->revision,
        state_str(eng->state),
        signer->key_id,
        mac_hex,
        now_mono_ms,
        utc_iso,
        devices_json,
        ob->enqueued_seq,
        outdoor_json,
        signer->peer_id,
        ob->qnx_boot_id,
        now_mono_ms,
        utc_iso,
        snap_id,
        next_snap
    );
    if (n_out <= 0 || (size_t)n_out >= buf_cap || (size_t)n_out > CLAWX_OUTBOX_MAX_MSG_BYTES) {
        return -1;
    }
    ob->snapshot_seq = next_snap;
    return n_out;
}

static int remaining_ms(uint64_t deadline) {
    uint64_t now = mono_now_ms();
    if (now >= deadline) {
        return 0;
    }
    return (int)((deadline - now > 60000ULL) ? 60000ULL : (deadline - now));
}

static bool http_post_json_bounded(
    const char *host_ip,
    uint16_t port,
    const char *path,
    const char *json_body,
    size_t body_len,
    uint32_t timeout_ms
) {
    char req[CLAWX_OUTBOX_MAX_MSG_BYTES + 256];
    char resp[512];
    struct sockaddr_in addr;
    struct pollfd pfd;
    uint64_t deadline = mono_now_ms() + (uint64_t)(timeout_ms < 100U ? 100U : (timeout_ms > 5000U ? 5000U : timeout_ms));
    int fd;
    int flags;
    int rc;
    int so_err = 0;
    socklen_t so_len = sizeof(so_err);
    int req_len;
    size_t sent = 0;
    size_t recvd = 0;
    int code = 0;

    req_len = snprintf(
        req,
        sizeof(req),
        "POST %s HTTP/1.1\r\n"
        "Host: %s:%u\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: %zu\r\n"
        "Connection: close\r\n\r\n",
        path,
        host_ip,
        (unsigned)port,
        body_len
    );
    if (req_len <= 0 || (size_t)req_len + body_len >= sizeof(req)) {
        return false;
    }
    memcpy(req + req_len, json_body, body_len);
    req_len += (int)body_len;

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, host_ip, &addr.sin_addr) != 1) {
        return false;
    }

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return false;
    }
    flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
        close(fd);
        return false;
    }

    rc = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
    if (rc < 0 && errno != EINPROGRESS) {
        close(fd);
        return false;
    }
    if (rc < 0) {
        pfd.fd = fd;
        pfd.events = POLLOUT;
        pfd.revents = 0;
        rc = poll(&pfd, 1, remaining_ms(deadline));
        if (rc <= 0 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &so_len) != 0 || so_err != 0) {
            close(fd);
            return false;
        }
    }

    while (sent < (size_t)req_len) {
        ssize_t n;
        int rem = remaining_ms(deadline);
        if (rem <= 0) {
            close(fd);
            return false;
        }
        pfd.fd = fd;
        pfd.events = POLLOUT;
        pfd.revents = 0;
        if (poll(&pfd, 1, rem) <= 0) {
            close(fd);
            return false;
        }
#if defined(MSG_NOSIGNAL)
        n = send(fd, req + sent, (size_t)req_len - sent, MSG_NOSIGNAL);
#else
        n = send(fd, req + sent, (size_t)req_len - sent, 0);
#endif
        if (n <= 0) {
            if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
                continue;
            }
            close(fd);
            return false;
        }
        sent += (size_t)n;
    }

    resp[0] = '\0';
    while (recvd + 1 < sizeof(resp)) {
        ssize_t n;
        int rem = remaining_ms(deadline);
        if (rem <= 0) {
            break;
        }
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, rem) <= 0) {
            break;
        }
        n = recv(fd, resp + recvd, sizeof(resp) - 1 - recvd, 0);
        if (n <= 0) {
            break;
        }
        recvd += (size_t)n;
        resp[recvd] = '\0';
        if (strstr(resp, "\r\n") != NULL) {
            break;
        }
    }
    close(fd);
    return (sscanf(resp, "HTTP/%*d.%*d %d", &code) == 1 && code >= 200 && code < 300);
}

clawx_outbox_status_t clawx_outbox_flush_http(
    clawx_outbox_t *ob,
    const clawx_outbox_signer_t *signer,
    const clawx_engine_t *eng,
    const char *adapter_ip,
    uint16_t adapter_port,
    const char *indoor_entity_id,
    const char *outdoor_entity_id,
    uint64_t now_mono_ms,
    const char *utc_iso,
    uint32_t timeout_ms,
    size_t *delivered_count_out
) {
    char snap_buf[CLAWX_OUTBOX_MAX_MSG_BYTES + 1];
    size_t delivered = 0;

    if (delivered_count_out) {
        *delivered_count_out = 0;
    }
    if (!ob || !signer || !eng || !adapter_ip || adapter_port == 0) {
        return CLAWX_OUTBOX_ERR_ARG;
    }

    /* Always suppress obsolete urgent entries before pushing queued history on reconnect. */
    (void)clawx_outbox_suppress_obsolete(ob, eng->event_id, eng->state);

    if (ob->need_reconnect_snapshot) {
        uint64_t prev_snap = ob->snapshot_seq;
        int snap_len = clawx_outbox_format_snapshot(
            snap_buf,
            sizeof(snap_buf),
            ob,
            signer,
            eng,
            indoor_entity_id,
            outdoor_entity_id,
            now_mono_ms,
            utc_iso
        );
        if (snap_len <= 0) {
            return CLAWX_OUTBOX_ERR_ARG;
        }
        if (!http_post_json_bounded(adapter_ip, adapter_port, "/ingest", snap_buf, (size_t)snap_len, timeout_ms)) {
            ob->snapshot_seq = prev_snap;
            return CLAWX_OUTBOX_ERR_HTTP;
        }
        ob->need_reconnect_snapshot = false;
        delivered += 1;
    }

    while (ob->count > 0) {
        clawx_outbox_entry_t *e = &ob->entries[0];
        if (e->obsolete_suppressed) {
            /* Do not replay obsolete urgent commands; remove from head cleanly. */
            if (e->seq > ob->delivered_seq) {
                ob->delivered_seq = e->seq;
            }
            if (ob->count > 1) {
                memmove(&ob->entries[0], &ob->entries[1], (ob->count - 1) * sizeof(ob->entries[0]));
            }
            ob->count--;
            continue;
        }
        if (!http_post_json_bounded(adapter_ip, adapter_port, "/ingest", e->payload, e->payload_len, timeout_ms)) {
            ob->need_reconnect_snapshot = true;
            if (delivered_count_out) {
                *delivered_count_out = delivered;
            }
            return CLAWX_OUTBOX_ERR_HTTP;
        }
        e->delivered = true;
        if (e->seq > ob->delivered_seq) {
            ob->delivered_seq = e->seq;
        }
        delivered += 1;
        if (ob->count > 1) {
            memmove(&ob->entries[0], &ob->entries[1], (ob->count - 1) * sizeof(ob->entries[0]));
        }
        ob->count--;
    }

    if (delivered_count_out) {
        *delivered_count_out = delivered;
    }
    return CLAWX_OUTBOX_OK;
}
