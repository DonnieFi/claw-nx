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
#define CLAWX_FORMAT_VER    2U

#define CLAWX_STATE_HDR_BYTES       16U
#define CLAWX_STATE_VER             3U
#define CLAWX_STATE_V2_BYTES        ((size_t)CLAWX_BOOT_ID_MAX + 36U)
#define CLAWX_STATE_BODY_BYTES      (CLAWX_STATE_V2_BYTES + 24U)
#define CLAWX_STATE_FILE_BYTES      (CLAWX_STATE_HDR_BYTES + CLAWX_STATE_BODY_BYTES)
#define CLAWX_OUTBOX_HDR_BYTES      48U
#define CLAWX_OUTBOX_ITEM_HDR_BYTES 20U

static void put_u16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void put_u32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static void put_u64_le(uint8_t *p, uint64_t v) {
    put_u32_le(p, (uint32_t)(v & 0xFFFFFFFFULL));
    put_u32_le(p + 4, (uint32_t)((v >> 32) & 0xFFFFFFFFULL));
}

static uint16_t get_u16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t get_u64_le(const uint8_t *p) {
    return (uint64_t)get_u32_le(p) | ((uint64_t)get_u32_le(p + 4) << 32);
}

static bool is_valid_state_u32(uint32_t v) {
    return v <= (uint32_t)CLAWX_STATE_WARNING_2;
}

static bool is_valid_class_u32(uint32_t v) {
    return v <= (uint32_t)CLAWX_CLASS_UNKNOWN;
}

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
#if defined(O_DIRECTORY)
    int dfd = open(dir_path, O_RDONLY | O_DIRECTORY);
#else
    int dfd = open(dir_path, O_RDONLY);
#endif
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
    if (qnx_boot_id && is_safe_json_token(qnx_boot_id)) {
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
    clawx_lifecycle_checkpoint_t loaded_cp;
    clawx_outbox_entry_t *tmp_entries = NULL;
    size_t tmp_count = 0;
    uint64_t tmp_next_seq;
    uint64_t tmp_durable_seq;
    uint64_t tmp_enqueued_seq;
    uint64_t tmp_delivered_seq;
    uint64_t tmp_snapshot_seq;
    uint64_t raised_ms = 0, deadline_ms = 0;
    bool have_state = false;
    bool have_outbox = false;
    int fd;

    if (!ob || ob->storage_dir[0] == '\0') {
        return CLAWX_OUTBOX_ERR_ARG;
    }

    memset(&loaded_cp, 0, sizeof(loaded_cp));
    tmp_next_seq = ob->next_seq;
    tmp_durable_seq = ob->durable_seq;
    tmp_enqueued_seq = ob->enqueued_seq;
    tmp_delivered_seq = ob->delivered_seq;
    tmp_snapshot_seq = ob->snapshot_seq;

    snprintf(state_path, sizeof(state_path), "%s/state.bin", ob->storage_dir);
    snprintf(outbox_path, sizeof(outbox_path), "%s/outbox.bin", ob->storage_dir);

    /* Phase 1: Read and validate state.bin into locals without mutating caller state. */
    fd = open(state_path, O_RDONLY);
    if (fd >= 0) {
        uint8_t raw[CLAWX_STATE_FILE_BYTES];
        uint32_t magic, ver, crc_stored, crc_calc;
        uint32_t st_u32, cls_u32;
        const uint8_t *body = raw + CLAWX_STATE_HDR_BYTES;
        bool ok = read_all(fd, raw, CLAWX_STATE_HDR_BYTES);
        size_t body_bytes = ok && get_u32_le(raw + 4) == CLAWX_STATE_VER
            ? CLAWX_STATE_BODY_BYTES : CLAWX_STATE_V2_BYTES;
        ok = ok && read_all(fd, raw + CLAWX_STATE_HDR_BYTES, body_bytes);
        close(fd);
        if (!ok) {
            return CLAWX_OUTBOX_ERR_CORRUPT;
        }
        magic = get_u32_le(raw + 0);
        ver = get_u32_le(raw + 4);
        crc_stored = get_u32_le(raw + 8);
        if (magic != CLAWX_STATE_MAGIC || (ver != 2U && ver != CLAWX_STATE_VER)) {
            return CLAWX_OUTBOX_ERR_CORRUPT;
        }
        crc_calc = crc32_update(0U, body, body_bytes);
        if (crc_calc != crc_stored) {
            return CLAWX_OUTBOX_ERR_CORRUPT;
        }
        st_u32 = get_u32_le(body + CLAWX_BOOT_ID_MAX + 8);
        cls_u32 = get_u32_le(body + CLAWX_BOOT_ID_MAX + 12);
        if (!is_valid_state_u32(st_u32) || !is_valid_class_u32(cls_u32)) {
            return CLAWX_OUTBOX_ERR_CORRUPT;
        }
        memcpy(loaded_cp.qnx_boot_id, body, CLAWX_BOOT_ID_MAX);
        loaded_cp.qnx_boot_id[CLAWX_BOOT_ID_MAX - 1] = '\0';
        loaded_cp.event_id = get_u32_le(body + CLAWX_BOOT_ID_MAX + 0);
        loaded_cp.revision = get_u32_le(body + CLAWX_BOOT_ID_MAX + 4);
        loaded_cp.state = (clawx_state_t)st_u32;
        loaded_cp.classification = (clawx_classification_t)cls_u32;
        loaded_cp.acked = (body[CLAWX_BOOT_ID_MAX + 16] != 0);
        loaded_cp.escalated = (body[CLAWX_BOOT_ID_MAX + 17] != 0);
        loaded_cp.outbox_watermark = get_u64_le(body + CLAWX_BOOT_ID_MAX + 20);
        loaded_cp.snapshot_seq = get_u64_le(body + CLAWX_BOOT_ID_MAX + 28);
        if (ver == CLAWX_STATE_VER && mono_now_ms() >= get_u64_le(body + CLAWX_STATE_V2_BYTES + 16)) {
            raised_ms = get_u64_le(body + CLAWX_STATE_V2_BYTES);
            deadline_ms = get_u64_le(body + CLAWX_STATE_V2_BYTES + 8);
        }
        have_state = true;
    }

    /* Phase 2: Read and validate outbox.bin into temporary storage before committing. */
    fd = open(outbox_path, O_RDONLY);
    if (fd >= 0) {
        uint8_t hdr_raw[CLAWX_OUTBOX_HDR_BYTES];
        uint32_t magic, ver, crc_stored, entry_count;
        uint64_t hdr_next_seq, hdr_durable_seq, hdr_delivered_seq, hdr_snapshot_seq;
        uint32_t running_crc = 0U;
        uint64_t max_item_seq = 0;
        size_t i;

        if (!read_all(fd, hdr_raw, sizeof(hdr_raw))) {
            close(fd);
            return CLAWX_OUTBOX_ERR_CORRUPT;
        }
        magic = get_u32_le(hdr_raw + 0);
        ver = get_u32_le(hdr_raw + 4);
        crc_stored = get_u32_le(hdr_raw + 8);
        entry_count = get_u32_le(hdr_raw + 12);
        hdr_next_seq = get_u64_le(hdr_raw + 16);
        hdr_durable_seq = get_u64_le(hdr_raw + 24);
        hdr_delivered_seq = get_u64_le(hdr_raw + 32);
        hdr_snapshot_seq = get_u64_le(hdr_raw + 40);

        if (magic != CLAWX_OUTBOX_MAGIC || ver != CLAWX_FORMAT_VER || entry_count > CLAWX_OUTBOX_MAX_ENTRIES) {
            close(fd);
            return CLAWX_OUTBOX_ERR_CORRUPT;
        }

        if (entry_count > 0) {
            tmp_entries = (clawx_outbox_entry_t *)calloc(entry_count, sizeof(*tmp_entries));
            if (!tmp_entries) {
                close(fd);
                return CLAWX_OUTBOX_ERR_IO;
            }
        }

        for (i = 0; i < entry_count; ++i) {
            uint8_t ih_raw[CLAWX_OUTBOX_ITEM_HDR_BYTES];
            clawx_outbox_entry_t *e = &tmp_entries[i];
            uint16_t plen;

            if (!read_all(fd, ih_raw, sizeof(ih_raw))) {
                close(fd);
                free(tmp_entries);
                return CLAWX_OUTBOX_ERR_CORRUPT;
            }
            plen = get_u16_le(ih_raw + 18);
            if (plen > CLAWX_OUTBOX_MAX_MSG_BYTES) {
                close(fd);
                free(tmp_entries);
                return CLAWX_OUTBOX_ERR_CORRUPT;
            }
            if (plen > 0 && !read_all(fd, e->payload, plen)) {
                close(fd);
                free(tmp_entries);
                return CLAWX_OUTBOX_ERR_CORRUPT;
            }
            e->payload[plen] = '\0';
            running_crc = crc32_update(running_crc, ih_raw, sizeof(ih_raw));
            running_crc = crc32_update(running_crc, (const uint8_t *)e->payload, plen);

            e->seq = get_u64_le(ih_raw + 0);
            e->event_id = get_u32_le(ih_raw + 8);
            e->revision = get_u32_le(ih_raw + 12);
            e->urgent = (ih_raw[16] != 0);
            e->obsolete_suppressed = (ih_raw[17] != 0);
            e->durable = true;
            e->delivered = false;
            e->payload_len = plen;
            if (e->seq > max_item_seq) {
                max_item_seq = e->seq;
            }
        }
        close(fd);
        if (running_crc != crc_stored) {
            free(tmp_entries);
            return CLAWX_OUTBOX_ERR_CORRUPT;
        }
        tmp_count = entry_count;
        if (hdr_next_seq > tmp_next_seq) {
            tmp_next_seq = hdr_next_seq;
        }
        if (max_item_seq >= tmp_next_seq) {
            tmp_next_seq = max_item_seq + 1;
        }
        tmp_durable_seq = (hdr_durable_seq > max_item_seq) ? hdr_durable_seq : max_item_seq;
        tmp_enqueued_seq = tmp_durable_seq;
        tmp_delivered_seq = hdr_delivered_seq;
        if (hdr_snapshot_seq > tmp_snapshot_seq) {
            tmp_snapshot_seq = hdr_snapshot_seq;
        }
        have_outbox = true;
    }

    /* Phase 3: Both files validated cleanly — commit transactionally to caller state. */
    if (have_state) {
        if (loaded_cp.snapshot_seq > tmp_snapshot_seq) {
            tmp_snapshot_seq = loaded_cp.snapshot_seq;
        }
        if (loaded_cp.outbox_watermark >= tmp_next_seq) {
            tmp_next_seq = loaded_cp.outbox_watermark + 1;
        }
        if (eng) {
            eng->event_id = loaded_cp.event_id;
            eng->revision = loaded_cp.revision;
            eng->state = loaded_cp.state;
            eng->classification = loaded_cp.classification;
            eng->warn1_raised_ms = raised_ms;
            eng->ack_deadline_ms = deadline_ms;
            eng->acked = loaded_cp.acked;
            eng->escalated = loaded_cp.escalated;
        }
        if (cp_out) {
            *cp_out = loaded_cp;
        }
    }
    if (have_outbox) {
        ob->count = tmp_count;
        if (tmp_count > 0) {
            memcpy(ob->entries, tmp_entries, tmp_count * sizeof(ob->entries[0]));
        }
        ob->durable_seq = tmp_durable_seq;
        ob->enqueued_seq = tmp_enqueued_seq;
        ob->delivered_seq = tmp_delivered_seq;
    }
    free(tmp_entries);
    ob->next_seq = tmp_next_seq;
    ob->snapshot_seq = tmp_snapshot_seq;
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
    /* Overload policy: drop obsolete-suppressed entries first, then oldest non-urgent telemetry,
     * preserving active urgent alerts whenever possible. */
    for (i = 0; i < ob->count; ++i) {
        if (ob->entries[i].obsolete_suppressed) {
            return i;
        }
    }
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

    if (!ob || !payload || payload_len == 0 || payload_len > CLAWX_OUTBOX_MAX_MSG_BYTES) {
        return CLAWX_OUTBOX_ERR_ARG;
    }

    if (ob->count >= CLAWX_OUTBOX_MAX_ENTRIES) {
        drop_entry_at(ob, pick_eviction_victim(ob));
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
    return CLAWX_OUTBOX_OK;
}

static size_t serialized_outbox_size(const clawx_outbox_t *ob) {
    size_t total = CLAWX_OUTBOX_HDR_BYTES;
    size_t i;
    for (i = 0; i < ob->count; ++i) {
        total += CLAWX_OUTBOX_ITEM_HDR_BYTES + ob->entries[i].payload_len;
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
    uint8_t state_raw[CLAWX_STATE_FILE_BYTES];
    uint8_t *buf;
    size_t total_outbox_bytes;
    size_t off;
    size_t i;
    uint32_t running_crc = 0U;
    uint32_t state_crc;
    clawx_outbox_status_t st;

    if (!ob || !eng || ob->storage_dir[0] == '\0') {
        return CLAWX_OUTBOX_ERR_ARG;
    }

    /* Enforce bounded storage budget by shedding oldest obsolete/non-urgent entries first. */
    while (ob->count > 0 &&
           (CLAWX_STATE_FILE_BYTES + serialized_outbox_size(ob)) > ob->max_disk_bytes) {
        drop_entry_at(ob, pick_eviction_victim(ob));
        ob->storage_full_errors += 1;
    }
    total_outbox_bytes = serialized_outbox_size(ob);
    if ((CLAWX_STATE_FILE_BYTES + total_outbox_bytes) > ob->max_disk_bytes) {
        ob->storage_full_errors += 1;
        return CLAWX_OUTBOX_ERR_FULL;
    }

    snprintf(state_path, sizeof(state_path), "%s/state.bin", ob->storage_dir);
    snprintf(state_tmp, sizeof(state_tmp), "%s/state.bin.tmp", ob->storage_dir);
    snprintf(outbox_path, sizeof(outbox_path), "%s/outbox.bin", ob->storage_dir);
    snprintf(outbox_tmp, sizeof(outbox_tmp), "%s/outbox.bin.tmp", ob->storage_dir);

    /* Step 1 (WAL order): serialize and atomically persist outbox.bin BEFORE state.bin so
     * state.bin never advances next_seq/watermark past entries not yet committed to outbox.bin. */
    buf = (uint8_t *)malloc(total_outbox_bytes);
    if (!buf) {
        return CLAWX_OUTBOX_ERR_IO;
    }

    off = CLAWX_OUTBOX_HDR_BYTES;
    for (i = 0; i < ob->count; ++i) {
        uint8_t *ih = buf + off;
        const clawx_outbox_entry_t *e = &ob->entries[i];
        put_u64_le(ih + 0, e->seq);
        put_u32_le(ih + 8, e->event_id);
        put_u32_le(ih + 12, e->revision);
        ih[16] = e->urgent ? 1U : 0U;
        ih[17] = e->obsolete_suppressed ? 1U : 0U;
        put_u16_le(ih + 18, e->payload_len);
        off += CLAWX_OUTBOX_ITEM_HDR_BYTES;

        memcpy(buf + off, e->payload, e->payload_len);
        off += e->payload_len;

        running_crc = crc32_update(running_crc, ih, CLAWX_OUTBOX_ITEM_HDR_BYTES);
        running_crc = crc32_update(running_crc, (const uint8_t *)e->payload, e->payload_len);
    }
    put_u32_le(buf + 0, CLAWX_OUTBOX_MAGIC);
    put_u32_le(buf + 4, CLAWX_FORMAT_VER);
    put_u32_le(buf + 8, running_crc);
    put_u32_le(buf + 12, (uint32_t)ob->count);
    put_u64_le(buf + 16, ob->next_seq);
    put_u64_le(buf + 24, ob->enqueued_seq);
    put_u64_le(buf + 32, ob->delivered_seq);
    put_u64_le(buf + 40, ob->snapshot_seq);

    st = atomic_write_file(ob->storage_dir, outbox_path, outbox_tmp, buf, total_outbox_bytes);
    free(buf);
    if (st != CLAWX_OUTBOX_OK) {
        if (st == CLAWX_OUTBOX_ERR_FULL) {
            ob->storage_full_errors += 1;
        }
        return st;
    }

    /* Step 2: serialize packed little-endian state.bin (zero compiler padding) and rename. */
    memset(state_raw, 0, sizeof(state_raw));
    {
        uint8_t *body = state_raw + CLAWX_STATE_HDR_BYTES;
        size_t boot_len = strlen(ob->qnx_boot_id);
        if (boot_len >= CLAWX_BOOT_ID_MAX) {
            boot_len = CLAWX_BOOT_ID_MAX - 1;
        }
        memcpy(body, ob->qnx_boot_id, boot_len);
        put_u32_le(body + CLAWX_BOOT_ID_MAX + 0, eng->event_id);
        put_u32_le(body + CLAWX_BOOT_ID_MAX + 4, eng->revision);
        put_u32_le(body + CLAWX_BOOT_ID_MAX + 8, (uint32_t)eng->state);
        put_u32_le(body + CLAWX_BOOT_ID_MAX + 12, (uint32_t)eng->classification);
        body[CLAWX_BOOT_ID_MAX + 16] = eng->acked ? 1U : 0U;
        body[CLAWX_BOOT_ID_MAX + 17] = eng->escalated ? 1U : 0U;
        put_u16_le(body + CLAWX_BOOT_ID_MAX + 18, 0U);
        put_u64_le(body + CLAWX_BOOT_ID_MAX + 20, ob->enqueued_seq);
        put_u64_le(body + CLAWX_BOOT_ID_MAX + 28, ob->snapshot_seq);
        put_u64_le(body + CLAWX_STATE_V2_BYTES, eng->warn1_raised_ms);
        put_u64_le(body + CLAWX_STATE_V2_BYTES + 8, eng->ack_deadline_ms);
        put_u64_le(body + CLAWX_STATE_V2_BYTES + 16, mono_now_ms());
        state_crc = crc32_update(0U, body, CLAWX_STATE_BODY_BYTES);
    }
    put_u32_le(state_raw + 0, CLAWX_STATE_MAGIC);
    put_u32_le(state_raw + 4, CLAWX_STATE_VER);
    put_u32_le(state_raw + 8, state_crc);
    put_u32_le(state_raw + 12, 0U);

    st = atomic_write_file(ob->storage_dir, state_path, state_tmp, state_raw, sizeof(state_raw));
    if (st != CLAWX_OUTBOX_OK) {
        if (st == CLAWX_OUTBOX_ERR_FULL) {
            ob->storage_full_errors += 1;
        }
        return st;
    }

    /* Durability acknowledged ONLY after both outbox journal & checkpoint fsync+rename succeed. */
    ob->durable_seq = ob->enqueued_seq;
    for (i = 0; i < ob->count; ++i) {
        ob->entries[i].durable = true;
    }
    return CLAWX_OUTBOX_OK;
}

size_t clawx_outbox_suppress_obsolete(
    clawx_outbox_t *ob,
    uint32_t current_event_id,
    uint32_t current_revision,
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
        if (!alert_active ||
            e->event_id < current_event_id ||
            (e->event_id == current_event_id && current_revision > 0 && e->revision < current_revision)) {
            e->obsolete_suppressed = true;
            ob->suppressed_obsolete_count += 1;
            newly_suppressed += 1;
        }
    }
    return newly_suppressed;
}

int clawx_outbox_format_escalation_cmd(
    char *buf,
    size_t buf_cap,
    const clawx_outbox_signer_t *signer,
    const clawx_action_t *action,
    uint64_t now_mono_ms,
    const char *utc_iso,
    const char *expires_utc_iso
) {
    char unsigned_msg[CLAWX_OUTBOX_MAX_MSG_BYTES + 1];
    char mac_hex[CLAWX_SHA256_HEX_LEN + 1];
    char cmd_id[64];
    char idem_key[64];
    uint32_t wire_rev;
    uint64_t exp_mono;
    int n_id;
    int n_ik;
    int n_uns;
    int n_out;

    if (!buf || buf_cap == 0 || !signer || !action ||
        !is_safe_json_token(signer->peer_id) || !is_safe_json_token(signer->key_id) ||
        !signer->secret || signer->secret[0] == '\0' ||
        !is_safe_json_token(utc_iso) || !is_safe_json_token(expires_utc_iso)) {
        return -1;
    }

    wire_rev = (action->revision > 0) ? action->revision : 1U;
    exp_mono = now_mono_ms + 300000ULL;
    n_id = snprintf(cmd_id, sizeof(cmd_id), "cmd-esc-ev%" PRIu32 "-rev%" PRIu32 "-%" PRIu64,
                    action->event_id, wire_rev, now_mono_ms);
    n_ik = snprintf(idem_key, sizeof(idem_key), "esc-ev%" PRIu32 "-rev%" PRIu32,
                    action->event_id, wire_rev);
    if (n_id <= 0 || (size_t)n_id >= sizeof(cmd_id) || n_ik <= 0 || (size_t)n_ik >= sizeof(idem_key)) {
        return -1;
    }

    /* Strict ASCII key order matching protocol/v1 actuator_command canonical JSON. */
    n_uns = snprintf(
        unsigned_msg,
        sizeof(unsigned_msg),
        "{\"action\":\"escalate_upstream\","
        "\"auth\":{\"key_id\":\"%s\",\"scheme\":\"hmac-sha256\"},"
        "\"command_id\":\"%s\",\"event_id\":%" PRIu32 ","
        "\"expires_mono_ms\":%" PRIu64 ",\"expires_utc\":\"%s\","
        "\"idempotency_key\":\"%s\",\"issued_mono_ms\":%" PRIu64 ","
        "\"issued_utc\":\"%s\",\"kind\":\"actuator_command\",\"locality\":\"wan\","
        "\"params\":{\"classification\":\"%s\",\"level\":\"%s\",\"room_fault\":%s,\"urgent\":%s},"
        "\"peer_id\":\"%s\",\"revision\":%" PRIu32 ",\"schema_version\":\"1.0.0\","
        "\"sent_mono_ms\":%" PRIu64 ",\"sent_utc\":\"%s\","
        "\"target_device_id\":\"openclaw.bridge\",\"target_entity_id\":\"escalation.upstream\"}",
        signer->key_id,
        cmd_id,
        action->event_id,
        exp_mono,
        expires_utc_iso,
        idem_key,
        now_mono_ms,
        utc_iso,
        class_str(action->classification),
        state_str(action->state),
        action->room_fault ? "true" : "false",
        action->urgent ? "true" : "false",
        signer->peer_id,
        wire_rev,
        now_mono_ms,
        utc_iso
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
        "{\"action\":\"escalate_upstream\","
        "\"auth\":{\"key_id\":\"%s\",\"mac\":\"%s\",\"scheme\":\"hmac-sha256\"},"
        "\"command_id\":\"%s\",\"event_id\":%" PRIu32 ","
        "\"expires_mono_ms\":%" PRIu64 ",\"expires_utc\":\"%s\","
        "\"idempotency_key\":\"%s\",\"issued_mono_ms\":%" PRIu64 ","
        "\"issued_utc\":\"%s\",\"kind\":\"actuator_command\",\"locality\":\"wan\","
        "\"params\":{\"classification\":\"%s\",\"level\":\"%s\",\"room_fault\":%s,\"urgent\":%s},"
        "\"peer_id\":\"%s\",\"revision\":%" PRIu32 ",\"schema_version\":\"1.0.0\","
        "\"sent_mono_ms\":%" PRIu64 ",\"sent_utc\":\"%s\","
        "\"target_device_id\":\"openclaw.bridge\",\"target_entity_id\":\"escalation.upstream\"}",
        signer->key_id,
        mac_hex,
        cmd_id,
        action->event_id,
        exp_mono,
        expires_utc_iso,
        idem_key,
        now_mono_ms,
        utc_iso,
        class_str(action->classification),
        state_str(action->state),
        action->room_fault ? "true" : "false",
        action->urgent ? "true" : "false",
        signer->peer_id,
        wire_rev,
        now_mono_ms,
        utc_iso
    );
    if (n_out <= 0 || (size_t)n_out >= buf_cap || (size_t)n_out > CLAWX_OUTBOX_MAX_MSG_BYTES) {
        return -1;
    }
    return n_out;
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
        !is_safe_json_token(signer->key_id) || !signer->secret || signer->secret[0] == '\0' ||
        !is_safe_json_token(ob->qnx_boot_id) ||
        !is_safe_json_token(indoor_entity_id) || !is_safe_json_token(outdoor_entity_id) ||
        !is_safe_json_token(utc_iso)) {
        return -1;
    }

    if (eng->indoor.seen) {
        bool indoor_fresh = eng->indoor.fresh &&
                            now_mono_ms >= eng->indoor.observed_ms &&
                            eng->indoor.freshness_ttl_ms > 0 &&
                            (now_mono_ms - eng->indoor.observed_ms) <= eng->indoor.freshness_ttl_ms;
        const char *fresh_s = indoor_fresh ? "fresh" : "unavailable";
        int nd;
        format_temp_mc(temp_str, sizeof(temp_str), eng->indoor.temp_mc);
        nd = snprintf(
            devices_json,
            sizeof(devices_json),
            "[{\"entity_id\":\"%s\",\"freshness\":\"%s\",\"last_observed_mono_ms\":%" PRIu64 ","
            "\"locality\":\"local_lan\",\"temp_c\":%s}]",
            indoor_entity_id,
            fresh_s,
            eng->indoor.observed_ms,
            temp_str
        );
        if (nd <= 0 || (size_t)nd >= sizeof(devices_json)) {
            return -1;
        }
    } else {
        snprintf(devices_json, sizeof(devices_json), "[]");
    }

    {
        clawx_outdoor_status_t ost = clawx_outdoor_status(eng, now_mono_ms);
        int no;
        if (ost == CLAWX_OUTDOOR_MISSING) {
            no = snprintf(
                outdoor_json,
                sizeof(outdoor_json),
                "{\"entity_id\":\"%s\",\"locality\":\"wan\",\"status\":\"missing\"}",
                outdoor_entity_id
            );
        } else {
            const char *ost_s = (ost == CLAWX_OUTDOOR_FRESH) ? "fresh" : "stale";
            format_temp_mc(temp_str, sizeof(temp_str), eng->outdoor.temp_mc);
            no = snprintf(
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
        if (no <= 0 || (size_t)no >= sizeof(outdoor_json)) {
            return -1;
        }
    }

    next_snap = ob->snapshot_seq + 1;
    {
        int ns = snprintf(snap_id, sizeof(snap_id), "snap-%s-%" PRIu64, ob->qnx_boot_id, next_snap);
        if (ns <= 0 || (size_t)ns >= sizeof(snap_id)) {
            return -1;
        }
    }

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

/* Returns HTTP status code (>0) on response, or -1 on transport/timeout/framing failure. */
static int http_post_json_bounded(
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
        return -1;
    }
    memcpy(req + req_len, json_body, body_len);
    req_len += (int)body_len;

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, host_ip, &addr.sin_addr) != 1) {
        return -1;
    }

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
        close(fd);
        return -1;
    }

    rc = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
    if (rc < 0 && errno != EINPROGRESS) {
        close(fd);
        return -1;
    }
    if (rc < 0) {
        for (;;) {
            int rem = remaining_ms(deadline);
            if (rem <= 0) {
                close(fd);
                return -1;
            }
            pfd.fd = fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            rc = poll(&pfd, 1, rem);
            if (rc < 0 && errno == EINTR) {
                continue;
            }
            if (rc <= 0 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &so_len) != 0 || so_err != 0) {
                close(fd);
                return -1;
            }
            break;
        }
    }

    while (sent < (size_t)req_len) {
        ssize_t n;
        int rem = remaining_ms(deadline);
        if (rem <= 0) {
            close(fd);
            return -1;
        }
        pfd.fd = fd;
        pfd.events = POLLOUT;
        pfd.revents = 0;
        rc = poll(&pfd, 1, rem);
        if (rc < 0 && errno == EINTR) {
            continue;
        }
        if (rc <= 0) {
            close(fd);
            return -1;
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
            return -1;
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
        rc = poll(&pfd, 1, rem);
        if (rc < 0 && errno == EINTR) {
            continue;
        }
        if (rc <= 0) {
            break;
        }
        n = recv(fd, resp + recvd, sizeof(resp) - 1 - recvd, 0);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            break;
        }
        if (n == 0) {
            break;
        }
        recvd += (size_t)n;
        resp[recvd] = '\0';
        if (strstr(resp, "\r\n") != NULL) {
            break;
        }
    }
    close(fd);
    if (sscanf(resp, "HTTP/%*d.%*d %d", &code) != 1 || code <= 0) {
        return -1;
    }
    return code;
}

int clawx_outbox_post_json(
    const char *adapter_ip,
    uint16_t adapter_port,
    const char *path,
    const char *body,
    size_t body_len,
    uint32_t timeout_ms
) {
    if (!adapter_ip || adapter_port == 0 || !path || !body || body_len == 0) {
        return -1;
    }
    return http_post_json_bounded(adapter_ip, adapter_port, path, body, body_len, timeout_ms);
}

static bool is_permanent_client_reject(int http_code) {
    /* Dead-letter permanently malformed payloads (400/404/405/413/422 etc.) so they cannot wedge
     * the head of the outbox forever, while retrying auth (401/403) and transient (408/429/5xx). */
    return (http_code >= 400 && http_code < 500 &&
            http_code != 401 && http_code != 403 &&
            http_code != 408 && http_code != 429);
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
    (void)clawx_outbox_suppress_obsolete(ob, eng->event_id, eng->revision, eng->state);

    if (ob->need_reconnect_snapshot) {
        uint64_t prev_snap = ob->snapshot_seq;
        int http_code;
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
        http_code = http_post_json_bounded(adapter_ip, adapter_port, "/ingest", snap_buf, (size_t)snap_len, timeout_ms);
        if (http_code < 200 || http_code >= 300) {
            ob->snapshot_seq = prev_snap;
            return CLAWX_OUTBOX_ERR_HTTP;
        }
        ob->need_reconnect_snapshot = false;
        delivered += 1;
    }

    while (ob->count > 0) {
        clawx_outbox_entry_t *e = &ob->entries[0];
        int http_code;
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
        http_code = http_post_json_bounded(adapter_ip, adapter_port, "/ingest", e->payload, e->payload_len, timeout_ms);
        if (http_code >= 200 && http_code < 300) {
            e->delivered = true;
            if (e->seq > ob->delivered_seq) {
                ob->delivered_seq = e->seq;
            }
            delivered += 1;
            if (ob->count > 1) {
                memmove(&ob->entries[0], &ob->entries[1], (ob->count - 1) * sizeof(ob->entries[0]));
            }
            ob->count--;
            continue;
        }
        if (is_permanent_client_reject(http_code)) {
            ob->dropped_permanent_4xx += 1;
            if (e->seq > ob->delivered_seq) {
                ob->delivered_seq = e->seq;
            }
            if (ob->count > 1) {
                memmove(&ob->entries[0], &ob->entries[1], (ob->count - 1) * sizeof(ob->entries[0]));
            }
            ob->count--;
            continue;
        }
        ob->need_reconnect_snapshot = true;
        if (delivered_count_out) {
            *delivered_count_out = delivered;
        }
        return CLAWX_OUTBOX_ERR_HTTP;
    }

    if (delivered_count_out) {
        *delivered_count_out = delivered;
    }
    return CLAWX_OUTBOX_OK;
}
