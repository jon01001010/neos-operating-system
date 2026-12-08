/* host_persist.c — key/value persistence for apps. */

#include "host_persist.h"
#include "host_time.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ─── Activity ring ───────────────────────────────────────────────
 * A small global ring of recent save/load/delete events, used by the
 * memdump UI module to show what's actually moving through the
 * key/value store. Size 16 — enough for "last few" without consuming
 * meaningful memory. Newest events overwrite oldest. */

#define HP_RING_SIZE  16
#define HP_RING_KEYLEN 31  /* truncated copy; UI window is narrow */

#define HP_OP_SAVE   1
#define HP_OP_LOAD   2
#define HP_OP_DELETE 3

typedef struct {
    uint8_t op;                    /* 0 = empty slot, else HP_OP_* */
    char    key[HP_RING_KEYLEN + 1];
    int32_t ts_ms;                 /* host_time_now_ms() at event time */
} hp_event;

static hp_event g_ring[HP_RING_SIZE];
/* Number of events ever recorded. Caps at HP_RING_SIZE for the iteration
 * count returned by host_persist_event_count, but we keep total just for
 * potential future use. */
static uint32_t g_ring_total = 0;

/* Newest-first index translation. The most recent event sits at
 * g_ring[(g_ring_total - 1) % SIZE]; idx 0 from the UI's perspective
 * means "newest". Returns -1 if idx out of range. */
static int hp_ring_idx(int newest_first_idx) {
    if (newest_first_idx < 0) return -1;
    int n = (g_ring_total < HP_RING_SIZE) ? (int)g_ring_total : HP_RING_SIZE;
    if (newest_first_idx >= n) return -1;
    /* Most recent is at (g_ring_total - 1) % SIZE; subtract idx going
     * backwards. C modulo on negative ints is well-defined for positives
     * if we add SIZE first. */
    int slot = (int)(g_ring_total - 1 - newest_first_idx) % HP_RING_SIZE;
    if (slot < 0) slot += HP_RING_SIZE;
    return slot;
}

static void hp_ring_record(uint8_t op, const char* key) {
    int slot = (int)(g_ring_total % HP_RING_SIZE);
    g_ring[slot].op = op;
    g_ring[slot].ts_ms = host_time_now_ms();
    if (key) {
        size_t klen = strlen(key);
        if (klen > HP_RING_KEYLEN) klen = HP_RING_KEYLEN;
        memcpy(g_ring[slot].key, key, klen);
        g_ring[slot].key[klen] = 0;
    } else {
        g_ring[slot].key[0] = 0;
    }
    g_ring_total++;
}

/* ─── Entry list (both backends share this in-memory representation) ── */

typedef struct hp_entry {
    char*    key;    /* owned, NUL-term */
    uint8_t* data;   /* owned */
    size_t   data_len;
    struct hp_entry* next;
} hp_entry;

typedef struct hp_state {
    char*                module_name;
    host_persist_config  cfg;
    hp_entry*            entries;
    FILE*                file_fp;   /* for FILE backend */

    /* For BLOCK backend: a write head (in bytes from start_lba * 512)
     * and a 512-byte sector buffer. We accumulate writes into the
     * buffer; when it fills, we flush to disk and advance. */
    uint64_t   blk_write_off;   /* byte offset from log start */
    uint8_t    blk_buf[512];
    uint32_t   blk_buf_used;    /* bytes currently in blk_buf */

    struct hp_state*     next;
} hp_state;

static hp_state* g_states = NULL;

static hp_state* find_state(const char* nm) {
    if (!nm) return NULL;
    for (hp_state* s = g_states; s; s = s->next)
        if (!strcmp(s->module_name, nm)) return s;
    return NULL;
}

/* ─── Backend availability ────────────────────────────────────────── */

int host_persist_backend_available(host_persist_backend b) {
    switch (b) {
        case HOST_PERSIST_BACKEND_MEMORY:
        case HOST_PERSIST_BACKEND_FILE:
        case HOST_PERSIST_BACKEND_NULL:
        case HOST_PERSIST_BACKEND_BLOCK:
            return 1;
        default: return 0;
    }
}
const char* host_persist_backend_name(host_persist_backend b) {
    switch (b) {
        case HOST_PERSIST_BACKEND_MEMORY: return "memory";
        case HOST_PERSIST_BACKEND_FILE:   return "file";
        case HOST_PERSIST_BACKEND_NULL:   return "null";
        case HOST_PERSIST_BACKEND_BLOCK:  return "block";
        default: return "unknown";
    }
}

/* ─── Entry operations (shared) ───────────────────────────────────── */

static void entry_free(hp_entry* e) {
    if (!e) return;
    free(e->key);
    free(e->data);
    free(e);
}

static hp_entry* entry_find(hp_state* s, const char* key) {
    for (hp_entry* e = s->entries; e; e = e->next)
        if (!strcmp(e->key, key)) return e;
    return NULL;
}

static int entry_put(hp_state* s, const char* key,
                     const uint8_t* data, size_t data_len) {
    hp_entry* e = entry_find(s, key);
    if (e) {
        /* Update in place. */
        uint8_t* nd = malloc(data_len + 1);
        if (!nd) return -1;
        memcpy(nd, data, data_len);
        nd[data_len] = 0; /* zero-terminate for string convenience */
        free(e->data);
        e->data = nd;
        e->data_len = data_len;
        return 0;
    }
    e = calloc(1, sizeof(hp_entry));
    if (!e) return -1;
    e->key = strdup(key);
    e->data = malloc(data_len + 1);
    if (!e->key || !e->data) { entry_free(e); return -1; }
    memcpy(e->data, data, data_len);
    e->data[data_len] = 0;
    e->data_len = data_len;
    e->next = s->entries;
    s->entries = e;
    return 0;
}

static void entry_remove(hp_state* s, const char* key) {
    hp_entry** pp = &s->entries;
    while (*pp) {
        if (!strcmp((*pp)->key, key)) {
            hp_entry* dead = *pp;
            *pp = dead->next;
            entry_free(dead);
            return;
        }
        pp = &(*pp)->next;
    }
}

/* ─── File backend: a simple append-only log ──────────────────────── */

/* Format (binary, little-endian):
 *   op:u8 (0=PUT, 1=DEL), key_len:u32, key_bytes, data_len:u32, data_bytes
 *   For DEL, data_len=0 and no data bytes follow.
 *
 * On open, replay the file into the in-memory list. On save/delete,
 * append a record. Occasional compaction rewrites the file from the
 * current in-memory state. */

#define HP_OP_PUT 0
#define HP_OP_DEL 1

static int file_write_u32(FILE* fp, uint32_t v) {
    uint8_t b[4] = { v & 0xFF, (v >> 8) & 0xFF, (v >> 16) & 0xFF, (v >> 24) & 0xFF };
    return fwrite(b, 1, 4, fp) == 4 ? 0 : -1;
}
static int file_read_u32(FILE* fp, uint32_t* out) {
    uint8_t b[4];
    if (fread(b, 1, 4, fp) != 4) return -1;
    *out = (uint32_t)b[0] | ((uint32_t)b[1] << 8)
         | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
    return 0;
}

static int file_append_put(hp_state* s, const char* key,
                           const uint8_t* data, size_t data_len) {
    if (!s->file_fp) return -1;
    uint8_t op = HP_OP_PUT;
    uint32_t klen = (uint32_t)strlen(key);
    if (fwrite(&op, 1, 1, s->file_fp) != 1) return -1;
    if (file_write_u32(s->file_fp, klen) != 0) return -1;
    if (fwrite(key, 1, klen, s->file_fp) != klen) return -1;
    if (file_write_u32(s->file_fp, (uint32_t)data_len) != 0) return -1;
    if (data_len > 0 && fwrite(data, 1, data_len, s->file_fp) != data_len) return -1;
    fflush(s->file_fp);
    return 0;
}

static int file_append_del(hp_state* s, const char* key) {
    if (!s->file_fp) return -1;
    uint8_t op = HP_OP_DEL;
    uint32_t klen = (uint32_t)strlen(key);
    if (fwrite(&op, 1, 1, s->file_fp) != 1) return -1;
    if (file_write_u32(s->file_fp, klen) != 0) return -1;
    if (fwrite(key, 1, klen, s->file_fp) != klen) return -1;
    if (file_write_u32(s->file_fp, 0) != 0) return -1;
    fflush(s->file_fp);
    return 0;
}

static int file_replay(hp_state* s, const char* path) {
    FILE* fp = fopen(path, "rb");
    if (!fp) return 0;  /* no file yet — fine */
    while (1) {
        uint8_t op;
        if (fread(&op, 1, 1, fp) != 1) break; /* EOF */
        uint32_t klen = 0;
        if (file_read_u32(fp, &klen) != 0) break;
        if (klen > 65536) break; /* corrupt, stop */
        char* key = malloc(klen + 1);
        if (!key) { fclose(fp); return -1; }
        if (fread(key, 1, klen, fp) != klen) { free(key); break; }
        key[klen] = 0;
        uint32_t dlen = 0;
        if (file_read_u32(fp, &dlen) != 0) { free(key); break; }
        if (dlen > 16 * 1024 * 1024) { free(key); break; } /* sanity */
        uint8_t* data = NULL;
        if (dlen > 0) {
            data = malloc(dlen);
            if (!data) { free(key); fclose(fp); return -1; }
            if (fread(data, 1, dlen, fp) != dlen) {
                free(key); free(data); break;
            }
        }
        if (op == HP_OP_PUT) {
            entry_put(s, key, data ? data : (const uint8_t*)"", dlen);
        } else if (op == HP_OP_DEL) {
            entry_remove(s, key);
        }
        free(key);
        free(data);
    }
    fclose(fp);
    return 0;
}

/* ─── BLOCK backend ──────────────────────────────────────────────────
 *
 * Wire format on disk: an append-only log. Each entry is
 *   [op:1] [klen:4 LE] [key bytes] [vlen:4 LE] [value bytes]
 *
 * We use OP codes shifted by 1 from the in-memory HP_OP_* enum so
 * that 0x00 is a sentinel meaning "unwritten / end of log" — a fresh
 * sector is zero, and that's how we know we've walked off the end of
 * the log. PUT in memory (HP_OP_PUT=0) becomes 1 on disk; DEL
 * (HP_OP_DEL=1) becomes 2.
 *
 * On boot, replay reads sectors sequentially from block_start_lba and
 * stops when it sees op=0 (or any unknown code).
 *
 * Limits: total log size = block_lba_count * 512 bytes. No wraparound,
 * no compaction yet — when the log fills, further writes fail. Future
 * iterations: write a header with read/write heads, allow reuse. */

#define HP_BLOCK_OP_PUT 0x01
#define HP_BLOCK_OP_DEL 0x02

/* Flush blk_buf to the current write position, then advance and clear. */
static int block_flush_buf(hp_state* s) {
    if (!s->cfg.block_write) return -1;
    /* Pad the rest of the buffer with zeros — replay's NUL-op-byte
     * sentinel relies on this. */
    if (s->blk_buf_used < sizeof(s->blk_buf)) {
        memset(s->blk_buf + s->blk_buf_used, 0,
               sizeof(s->blk_buf) - s->blk_buf_used);
    }
    uint64_t lba = s->cfg.block_start_lba +
                   (s->blk_write_off / 512);
    if (lba >= s->cfg.block_start_lba + s->cfg.block_lba_count) {
        return -1;  /* log full */
    }
    int rc = s->cfg.block_write(s->cfg.block_ctx, lba, 1, s->blk_buf);
    if (rc != 0) return rc;
    s->blk_write_off += sizeof(s->blk_buf);
    s->blk_buf_used = 0;
    return 0;
}

/* Append `len` bytes to blk_buf, flushing as needed. */
static int block_append(hp_state* s, const uint8_t* bytes, size_t len) {
    while (len > 0) {
        size_t avail = sizeof(s->blk_buf) - s->blk_buf_used;
        size_t take = (len < avail) ? len : avail;
        memcpy(s->blk_buf + s->blk_buf_used, bytes, take);
        s->blk_buf_used += take;
        bytes += take;
        len   -= take;
        if (s->blk_buf_used == sizeof(s->blk_buf)) {
            if (block_flush_buf(s) != 0) return -1;
        }
    }
    return 0;
}

/* Append a u32 little-endian. */
static int block_append_u32(hp_state* s, uint32_t v) {
    uint8_t b[4] = {
        (uint8_t)(v & 0xFF), (uint8_t)((v >> 8) & 0xFF),
        (uint8_t)((v >> 16) & 0xFF), (uint8_t)((v >> 24) & 0xFF)
    };
    return block_append(s, b, 4);
}

/* Force flush the partial sector (if any) so puts that should survive
 * power loss are durable. We then rewind blk_write_off to point AT the
 * just-written sector so subsequent writes overwrite the partial data
 * and continue cleanly. */
static int block_sync(hp_state* s) {
    if (s->blk_buf_used == 0) return 0;
    /* Save the partial buffer so we can restore it after the flush. */
    uint8_t tmp[512];
    uint32_t tmp_used = s->blk_buf_used;
    memcpy(tmp, s->blk_buf, sizeof(tmp));
    int rc = block_flush_buf(s);
    if (rc != 0) return rc;
    /* Rewind to the sector we just wrote so further appends overwrite
     * the trailing zeros. The replay logic stops at NUL ops, so this
     * mirrors the in-buffer state. */
    s->blk_write_off -= 512;
    s->blk_buf_used = tmp_used;
    memcpy(s->blk_buf, tmp, sizeof(tmp));
    return 0;
}

static int block_append_put(hp_state* s, const char* key,
                            const uint8_t* data, size_t data_len) {
    uint8_t op = HP_BLOCK_OP_PUT;
    uint32_t klen = (uint32_t)strlen(key);
    if (block_append(s, &op, 1) != 0) return -1;
    if (block_append_u32(s, klen) != 0) return -1;
    if (block_append(s, (const uint8_t*)key, klen) != 0) return -1;
    if (block_append_u32(s, (uint32_t)data_len) != 0) return -1;
    if (data_len > 0 && block_append(s, data, data_len) != 0) return -1;
    return block_sync(s);
}

static int block_append_del(hp_state* s, const char* key) {
    uint8_t op = HP_BLOCK_OP_DEL;
    uint32_t klen = (uint32_t)strlen(key);
    if (block_append(s, &op, 1) != 0) return -1;
    if (block_append_u32(s, klen) != 0) return -1;
    if (block_append(s, (const uint8_t*)key, klen) != 0) return -1;
    if (block_append_u32(s, 0) != 0) return -1;
    return block_sync(s);
}

/* Read the log into a contiguous buffer in RAM, then walk it. Callers
 * shouldn't reserve more than a few MB. */
static int block_replay(hp_state* s) {
    if (!s->cfg.block_read) return -1;
    if (s->cfg.block_lba_count == 0) return -1;
    size_t total = (size_t)s->cfg.block_lba_count * 512;
    uint8_t* buf = calloc(1, total);
    if (!buf) return -1;
    /* Read in chunks and stop at the first chunk that is entirely zero:
     * the log ends there, so boot time follows the log's size, not the
     * size of the region reserved for it. */
    enum { CHUNK = 32 };
    for (uint64_t b = 0; b < s->cfg.block_lba_count; b += CHUNK) {
        uint32_t n = (uint32_t)(s->cfg.block_lba_count - b < CHUNK
                                ? s->cfg.block_lba_count - b : CHUNK);
        uint8_t* dst = buf + (size_t)b * 512;
        int rc = s->cfg.block_read(s->cfg.block_ctx,
                                   s->cfg.block_start_lba + b, n, dst);
        if (rc != 0) { free(buf); return rc; }
        size_t i, len = (size_t)n * 512;
        for (i = 0; i < len && dst[i] == 0; i++) {}
        if (i == len) break;
    }

    size_t pos = 0;
    while (pos < total) {
        uint8_t op = buf[pos];
        if (op == 0) break;  /* end of log (sector zero-pad) */
        if (op != HP_BLOCK_OP_PUT && op != HP_BLOCK_OP_DEL) break;  /* corrupt */
        pos++;
        if (pos + 4 > total) break;
        uint32_t klen = (uint32_t)buf[pos] |
                        ((uint32_t)buf[pos + 1] << 8) |
                        ((uint32_t)buf[pos + 2] << 16) |
                        ((uint32_t)buf[pos + 3] << 24);
        pos += 4;
        if (klen > 65536 || pos + klen > total) break;
        char* key = malloc(klen + 1);
        if (!key) { free(buf); return -1; }
        memcpy(key, buf + pos, klen);
        key[klen] = 0;
        pos += klen;
        if (pos + 4 > total) { free(key); break; }
        uint32_t dlen = (uint32_t)buf[pos] |
                        ((uint32_t)buf[pos + 1] << 8) |
                        ((uint32_t)buf[pos + 2] << 16) |
                        ((uint32_t)buf[pos + 3] << 24);
        pos += 4;
        if (dlen > 16 * 1024 * 1024 || pos + dlen > total) {
            free(key); break;
        }
        if (op == HP_BLOCK_OP_PUT) {
            entry_put(s, key,
                      dlen > 0 ? buf + pos : (const uint8_t*)"",
                      dlen);
        } else {
            entry_remove(s, key);
        }
        free(key);
        pos += dlen;
    }
    /* Set the write head to the first sector containing any zero op,
     * which is also the next sector boundary after the live log. */
    s->blk_write_off = (pos / 512) * 512;
    /* Pre-load blk_buf with the partial sector so we continue
     * appending at the right position. */
    if (pos % 512 != 0) {
        size_t sec_start = (pos / 512) * 512;
        memcpy(s->blk_buf, buf + sec_start, pos - sec_start);
        s->blk_buf_used = (uint32_t)(pos - sec_start);
    }
    free(buf);
    return 0;
}

/* ─── Native-function adapters ────────────────────────────────────── */

/* Helpers to read/write app memory through the callbacks. */
static int read_cstring(hp_state* s, uint32_t addr,
                        char* buf, size_t max) {
    if (!s->cfg.mem_read) return -1;
    size_t got = 0;
    int rc = s->cfg.mem_read(s->cfg.mem_user, addr,
                             (uint8_t*)buf, max - 1, &got);
    if (rc != 0) return rc;
    buf[got] = 0;
    return 0;
}
static int read_bytes(hp_state* s, uint32_t addr,
                      uint8_t* buf, size_t max, size_t* out_len) {
    if (!s->cfg.mem_read) return -1;
    return s->cfg.mem_read(s->cfg.mem_user, addr, buf, max, out_len);
}
static int write_bytes(hp_state* s, uint32_t addr,
                       const uint8_t* buf, size_t len) {
    if (!s->cfg.mem_write) return -1;
    return s->cfg.mem_write(s->cfg.mem_user, addr, buf, len);
}

static void write_u32_le(uint8_t* b, uint32_t v) {
    b[0] = v & 0xFF; b[1] = (v >> 8) & 0xFF;
    b[2] = (v >> 16) & 0xFF; b[3] = (v >> 24) & 0xFF;
}

static int p_save(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hp_state* s = (hp_state*)user;
    if (n_args != 2) return K_ERR_BAD_ARGS;
    if (s->cfg.backend == HOST_PERSIST_BACKEND_NULL) return K_OK;

    char key[1024];
    size_t kmax = s->cfg.max_key_bytes ? s->cfg.max_key_bytes : 256;
    if (kmax >= sizeof(key)) kmax = sizeof(key) - 1;
    if (read_cstring(s, (uint32_t)args[0].v.i32, key, kmax + 1) != 0)
        return K_OK;  /* silently ignore (matches live host behavior) */

    size_t dmax = s->cfg.max_data_bytes ? s->cfg.max_data_bytes : 4096;
    uint8_t* data = malloc(dmax);
    if (!data) return K_ERR_OOM;
    size_t got = 0;
    if (read_bytes(s, (uint32_t)args[1].v.i32, data, dmax, &got) != 0) {
        free(data);
        return K_OK;
    }

    /* NUL-terminated string convention: if we see a NUL within got bytes,
     * that's the actual length. If not, we use got. */
    size_t actual_len = got;
    for (size_t i = 0; i < got; i++) {
        if (data[i] == 0) { actual_len = i; break; }
    }

    entry_put(s, key, data, actual_len);

    if (s->cfg.backend == HOST_PERSIST_BACKEND_FILE) {
        file_append_put(s, key, data, actual_len);
    } else if (s->cfg.backend == HOST_PERSIST_BACKEND_BLOCK) {
        block_append_put(s, key, data, actual_len);
    }

    hp_ring_record(HP_OP_SAVE, key);

    free(data);
    return K_OK;
}

static int p_load(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    hp_state* s = (hp_state*)user;
    if (n_args != 1) return K_ERR_BAD_ARGS;
    if (!result) return K_ERR_BAD_ARGS;
    result->t = WT_I32;
    result->v.i32 = 0;

    if (s->cfg.backend == HOST_PERSIST_BACKEND_NULL) return K_OK;

    char key[1024];
    size_t kmax = s->cfg.max_key_bytes ? s->cfg.max_key_bytes : 256;
    if (kmax >= sizeof(key)) kmax = sizeof(key) - 1;
    if (read_cstring(s, (uint32_t)args[0].v.i32, key, kmax + 1) != 0)
        return K_OK;

    hp_entry* e = entry_find(s, key);

    /* Record the load attempt regardless of success — the user wants to
     * see "what's getting pulled" which includes lookups for missing
     * keys (a misspelled module key gives a useful debug clue). */
    hp_ring_record(HP_OP_LOAD, key);

    if (!e) return K_OK;  /* not found, result stays 0 */

    uint32_t scratch = s->cfg.scratch_addr ? s->cfg.scratch_addr : 8192;
    /* Write [len:i32][bytes...] at scratch. */
    uint8_t hdr[4];
    write_u32_le(hdr, (uint32_t)e->data_len);
    if (write_bytes(s, scratch, hdr, 4) != 0) return K_OK;
    if (e->data_len > 0 &&
        write_bytes(s, scratch + 4, e->data, e->data_len) != 0) return K_OK;

    result->v.i32 = (int32_t)scratch;
    return K_OK;
}

static int p_list(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)args;
    hp_state* s = (hp_state*)user;
    if (n_args != 0) return K_ERR_BAD_ARGS;
    if (!result) return K_ERR_BAD_ARGS;
    result->t = WT_I32;
    result->v.i32 = 0;

    if (s->cfg.backend == HOST_PERSIST_BACKEND_NULL) return K_OK;
    if (!s->entries) return K_OK;

    uint32_t scratch = s->cfg.scratch_addr ? s->cfg.scratch_addr : 8192;

    /* Compute total size: [count:i32][key0\0][key1\0]... */
    uint32_t count = 0;
    size_t total = 4;
    for (hp_entry* e = s->entries; e; e = e->next) {
        count++;
        total += strlen(e->key) + 1;
    }
    if (total > 65536) return K_OK; /* too big, bail */

    uint8_t* buf = malloc(total);
    if (!buf) return K_ERR_OOM;
    write_u32_le(buf, count);
    size_t pos = 4;
    for (hp_entry* e = s->entries; e; e = e->next) {
        size_t n = strlen(e->key);
        memcpy(buf + pos, e->key, n);
        buf[pos + n] = 0;
        pos += n + 1;
    }
    if (write_bytes(s, scratch, buf, total) == 0) {
        result->v.i32 = (int32_t)scratch;
    }
    free(buf);
    return K_OK;
}

static int p_delete(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hp_state* s = (hp_state*)user;
    if (n_args != 1) return K_ERR_BAD_ARGS;
    if (s->cfg.backend == HOST_PERSIST_BACKEND_NULL) return K_OK;

    char key[1024];
    size_t kmax = s->cfg.max_key_bytes ? s->cfg.max_key_bytes : 256;
    if (kmax >= sizeof(key)) kmax = sizeof(key) - 1;
    if (read_cstring(s, (uint32_t)args[0].v.i32, key, kmax + 1) != 0)
        return K_OK;

    entry_remove(s, key);
    if (s->cfg.backend == HOST_PERSIST_BACKEND_FILE) {
        file_append_del(s, key);
    } else if (s->cfg.backend == HOST_PERSIST_BACKEND_BLOCK) {
        block_append_del(s, key);
    }
    hp_ring_record(HP_OP_DELETE, key);
    return K_OK;
}

/* ─── Observability primitives ────────────────────────────────────
 *
 * These let an NB module enumerate the current entry list. The list
 * is a singly-linked list internally (newest at head), so iteration
 * by index is O(N) — fine for a small UI inspector. NB callers should
 * cache the count once per frame and walk indices 0..count-1. */

static hp_entry* hp_get_at(hp_state* s, int idx) {
    int i = 0;
    for (hp_entry* e = s->entries; e; e = e->next, i++) {
        if (i == idx) return e;
    }
    return NULL;
}

/* host_persist_count_entries() -> i32 */
static int p_count_entries(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)args;
    hp_state* s = (hp_state*)user;
    if (n_args != 0) return K_ERR_BAD_ARGS;
    if (!result) return K_ERR_BAD_ARGS;
    int n = 0;
    for (hp_entry* e = s->entries; e; e = e->next) n++;
    result->t = WT_I32;
    result->v.i32 = n;
    return K_OK;
}

/* host_persist_get_key(idx, dst_addr, max_len) -> i32 (bytes written, excl NUL) */
static int p_get_key(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    hp_state* s = (hp_state*)user;
    if (n_args != 3) return K_ERR_BAD_ARGS;
    if (!result) return K_ERR_BAD_ARGS;
    result->t = WT_I32;
    result->v.i32 = 0;
    int idx = args[0].v.i32;
    uint32_t dst = (uint32_t)args[1].v.i32;
    int max_len = args[2].v.i32;
    if (max_len <= 0) return K_OK;
    hp_entry* e = hp_get_at(s, idx);
    if (!e || !e->key) return K_OK;
    size_t klen = strlen(e->key);
    if ((int)klen > max_len) klen = (size_t)max_len;
    if (write_bytes(s, dst, (const uint8_t*)e->key, klen) != 0) return K_OK;
    /* NUL-terminate if we have room */
    if ((int)klen < max_len) {
        uint8_t z = 0;
        write_bytes(s, dst + (uint32_t)klen, &z, 1);
    }
    result->v.i32 = (int32_t)klen;
    return K_OK;
}

/* host_persist_get_size(idx) -> i32 (data_len, or -1 if idx out of range) */
static int p_get_size(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    hp_state* s = (hp_state*)user;
    if (n_args != 1) return K_ERR_BAD_ARGS;
    if (!result) return K_ERR_BAD_ARGS;
    result->t = WT_I32;
    int idx = args[0].v.i32;
    hp_entry* e = hp_get_at(s, idx);
    if (!e) { result->v.i32 = -1; return K_OK; }
    result->v.i32 = (int32_t)e->data_len;
    return K_OK;
}

/* ─── Activity ring observability ─────────────────────────────────
 *
 * Read-only access to the global ring of recent save/load/delete
 * events. Used by memdump's bottom pane. NB callers walk indices
 * 0..count-1, with 0 = newest. */

/* host_persist_event_count() -> i32 — number of events available
 * (capped at HP_RING_SIZE). */
static int p_event_count(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user; (void)args;
    if (n_args != 0) return K_ERR_BAD_ARGS;
    if (!result) return K_ERR_BAD_ARGS;
    int n = (g_ring_total < HP_RING_SIZE) ? (int)g_ring_total : HP_RING_SIZE;
    result->t = WT_I32;
    result->v.i32 = n;
    return K_OK;
}

/* host_persist_event_op(idx) -> i32 — op code (1/2/3) for event at
 * idx (0 = newest), or -1 if idx out of range. */
static int p_event_op(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user;
    if (n_args != 1) return K_ERR_BAD_ARGS;
    if (!result) return K_ERR_BAD_ARGS;
    result->t = WT_I32;
    int slot = hp_ring_idx(args[0].v.i32);
    result->v.i32 = (slot < 0) ? -1 : (int32_t)g_ring[slot].op;
    return K_OK;
}

/* host_persist_event_key(idx, dst, max_len) -> i32 — bytes written
 * (excluding NUL). 0 if idx out of range. */
static int p_event_key(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    hp_state* s = (hp_state*)user;
    if (n_args != 3) return K_ERR_BAD_ARGS;
    if (!result) return K_ERR_BAD_ARGS;
    result->t = WT_I32;
    result->v.i32 = 0;
    int slot = hp_ring_idx(args[0].v.i32);
    if (slot < 0) return K_OK;
    uint32_t dst = (uint32_t)args[1].v.i32;
    int max_len = args[2].v.i32;
    if (max_len <= 0) return K_OK;
    size_t klen = strlen(g_ring[slot].key);
    if ((int)klen > max_len) klen = (size_t)max_len;
    if (write_bytes(s, dst, (const uint8_t*)g_ring[slot].key, klen) != 0) return K_OK;
    if ((int)klen < max_len) {
        uint8_t z = 0;
        write_bytes(s, dst + (uint32_t)klen, &z, 1);
    }
    result->v.i32 = (int32_t)klen;
    return K_OK;
}

/* host_persist_event_age_ms(idx) -> i32 — milliseconds since the
 * event happened, or -1 if idx out of range. */
static int p_event_age_ms(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user;
    if (n_args != 1) return K_ERR_BAD_ARGS;
    if (!result) return K_ERR_BAD_ARGS;
    result->t = WT_I32;
    int slot = hp_ring_idx(args[0].v.i32);
    if (slot < 0) { result->v.i32 = -1; return K_OK; }
    int32_t now = host_time_now_ms();
    int32_t age = now - g_ring[slot].ts_ms;
    if (age < 0) age = 0;  /* clock wrap */
    result->v.i32 = age;
    return K_OK;
}

/* Direct put — for native callers (test/seed code in kernel_main.c).
 * Goes through the same entry_put path that p_save uses, so it's
 * indistinguishable from a save originating from an NB module. */
int host_persist_put_string(const char* module_name,
                            const char* key, const char* value) {
    hp_state* s = find_state(module_name);
    if (!s || !key) return -1;
    size_t vlen = value ? strlen(value) : 0;
    int rc = entry_put(s, key,
                       value ? (const uint8_t*)value : (const uint8_t*)"",
                       vlen);
    if (rc != 0) return rc;
    if (s->cfg.backend == HOST_PERSIST_BACKEND_FILE) {
        file_append_put(s, key,
                        value ? (const uint8_t*)value : (const uint8_t*)"",
                        vlen);
    } else if (s->cfg.backend == HOST_PERSIST_BACKEND_BLOCK) {
        block_append_put(s, key,
                         value ? (const uint8_t*)value : (const uint8_t*)"",
                         vlen);
    }
    hp_ring_record(HP_OP_SAVE, key);
    return 0;
}

/* Direct delete — mirror of put_string for native callers. Removes the
 * entry under `key` (no error if missing) and records a delete event
 * in the activity ring. */
int host_persist_delete_string(const char* module_name, const char* key) {
    hp_state* s = find_state(module_name);
    if (!s || !key) return -1;
    entry_remove(s, key);
    if (s->cfg.backend == HOST_PERSIST_BACKEND_FILE) {
        file_append_del(s, key);
    } else if (s->cfg.backend == HOST_PERSIST_BACKEND_BLOCK) {
        block_append_del(s, key);
    }
    hp_ring_record(HP_OP_DELETE, key);
    return 0;
}

/* ─── Registration ────────────────────────────────────────────────── */

int host_persist_register(kernel_t* k, const char* module_name,
                          const host_persist_config* cfg) {
    if (!k || !module_name || !cfg) return K_ERR_BAD_ARGS;
    if (find_state(module_name)) return K_ERR_DUPLICATE;

    hp_state* s = calloc(1, sizeof(hp_state));
    if (!s) return K_ERR_OOM;
    s->module_name = strdup(module_name);
    if (!s->module_name) { free(s); return K_ERR_OOM; }
    s->cfg = *cfg;

    /* File backend setup: replay then open for append. */
    if (cfg->backend == HOST_PERSIST_BACKEND_FILE) {
        if (!cfg->path) {
            free(s->module_name); free(s);
            return K_ERR_BAD_ARGS;
        }
        if (file_replay(s, cfg->path) != 0) {
            /* Non-fatal; just means we start empty */
        }
        s->file_fp = fopen(cfg->path, "ab");
        if (!s->file_fp) {
            /* hp_entry cleanup */
            hp_entry* e = s->entries;
            while (e) { hp_entry* n = e->next; entry_free(e); e = n; }
            free(s->module_name); free(s);
            return K_ERR_INTERNAL;
        }
    }

    /* Block backend setup: validate callbacks, replay log to rebuild
     * the in-memory hash, then continue from the next sector. */
    if (cfg->backend == HOST_PERSIST_BACKEND_BLOCK) {
        if (!cfg->block_read || !cfg->block_write ||
            cfg->block_lba_count == 0) {
            free(s->module_name); free(s);
            return K_ERR_BAD_ARGS;
        }
        if (block_replay(s) != 0) {
            /* Non-fatal: we couldn't read the disk; start empty */
            s->blk_write_off = 0;
            s->blk_buf_used = 0;
        }
    }

    int rc = kernel_register_module(k, module_name, MODULE_DRIVER_INPROC, NULL);
    if (rc != K_OK) goto fail;

    wasm_type p1[1] = { WT_I32 };
    wasm_type p2[2] = { WT_I32, WT_I32 };

    rc = kernel_register_function(k, module_name, "host_persist_save",
                                  p2, 2, WT_VOID, p_save, 0, s);
    if (rc != K_OK) goto fail_kernel;
    rc = kernel_register_function(k, module_name, "host_persist_load",
                                  p1, 1, WT_I32, p_load, 0, s);
    if (rc != K_OK) goto fail_kernel;
    rc = kernel_register_function(k, module_name, "host_persist_list",
                                  NULL, 0, WT_I32, p_list, 0, s);
    if (rc != K_OK) goto fail_kernel;
    rc = kernel_register_function(k, module_name, "host_persist_delete",
                                  p1, 1, WT_VOID, p_delete, 0, s);
    if (rc != K_OK) goto fail_kernel;

    /* Observability for the memdump UI module. */
    wasm_type p3[3] = { WT_I32, WT_I32, WT_I32 };
    rc = kernel_register_function(k, module_name, "host_persist_count_entries",
                                  NULL, 0, WT_I32, p_count_entries, 0, s);
    if (rc != K_OK) goto fail_kernel;
    rc = kernel_register_function(k, module_name, "host_persist_get_key",
                                  p3, 3, WT_I32, p_get_key, 0, s);
    if (rc != K_OK) goto fail_kernel;
    rc = kernel_register_function(k, module_name, "host_persist_get_size",
                                  p1, 1, WT_I32, p_get_size, 0, s);
    if (rc != K_OK) goto fail_kernel;

    /* Activity ring — event-stream observability for memdump's
     * bottom pane. The ring is global (one per process, not per
     * state), but the key-write handler still needs `s` to do the
     * memory write through the right callback. */
    rc = kernel_register_function(k, module_name, "host_persist_event_count",
                                  NULL, 0, WT_I32, p_event_count, 0, s);
    if (rc != K_OK) goto fail_kernel;
    rc = kernel_register_function(k, module_name, "host_persist_event_op",
                                  p1, 1, WT_I32, p_event_op, 0, s);
    if (rc != K_OK) goto fail_kernel;
    rc = kernel_register_function(k, module_name, "host_persist_event_key",
                                  p3, 3, WT_I32, p_event_key, 0, s);
    if (rc != K_OK) goto fail_kernel;
    rc = kernel_register_function(k, module_name, "host_persist_event_age_ms",
                                  p1, 1, WT_I32, p_event_age_ms, 0, s);
    if (rc != K_OK) goto fail_kernel;

    rc = kernel_mark_ready(k, module_name);
    if (rc != K_OK) goto fail_kernel;

    s->next = g_states;
    g_states = s;
    return K_OK;

fail_kernel:
    kernel_unregister_module(k, module_name);
fail:
    if (s->file_fp) fclose(s->file_fp);
    { hp_entry* e = s->entries;
      while (e) { hp_entry* n = e->next; entry_free(e); e = n; } }
    free(s->module_name);
    free(s);
    return rc;
}

int host_persist_reconfigure(const char* module_name,
                             const host_persist_config* cfg) {
    if (!module_name || !cfg) return K_ERR_BAD_ARGS;
    hp_state* s = find_state(module_name);
    if (!s) return K_ERR_NO_SUCH_MODULE;
    /* Simple: update config fields that don't require re-init. For
     * backend or path changes, caller should shutdown + re-register. */
    s->cfg.mem_read = cfg->mem_read;
    s->cfg.mem_write = cfg->mem_write;
    s->cfg.mem_user = cfg->mem_user;
    if (cfg->scratch_addr) s->cfg.scratch_addr = cfg->scratch_addr;
    if (cfg->max_key_bytes) s->cfg.max_key_bytes = cfg->max_key_bytes;
    if (cfg->max_data_bytes) s->cfg.max_data_bytes = cfg->max_data_bytes;
    return K_OK;
}

void host_persist_shutdown(kernel_t* k, const char* module_name) {
    if (!module_name) return;
    hp_state** pp = &g_states;
    while (*pp) {
        if (!strcmp((*pp)->module_name, module_name)) {
            hp_state* dead = *pp;
            *pp = dead->next;
            if (k) kernel_unregister_module(k, module_name);
            if (dead->file_fp) fclose(dead->file_fp);
            hp_entry* e = dead->entries;
            while (e) { hp_entry* n = e->next; entry_free(e); e = n; }
            free(dead->module_name);
            free(dead);
            return;
        }
        pp = &(*pp)->next;
    }
}

int host_persist_count(const char* module_name) {
    hp_state* s = find_state(module_name);
    if (!s) return -1;
    int n = 0;
    for (hp_entry* e = s->entries; e; e = e->next) n++;
    return n;
}

/* Direct read for native callers. Copies the value (NUL-terminated,
 * truncated to max-1) and returns its full length, or -1 if absent. */
int host_persist_get_string(const char* module_name, const char* key,
                            char* out, size_t max) {
    hp_state* s = find_state(module_name);
    if (!s || !key || !out || max == 0) return -1;
    hp_entry* e = entry_find(s, key);
    if (!e) return -1;
    size_t n = e->data_len < max - 1 ? e->data_len : max - 1;
    memcpy(out, e->data, n);
    out[n] = 0;
    return (int)e->data_len;
}

/* Key of the idx-th entry, or -1 past the end. */
int host_persist_key_at(const char* module_name, int idx, char* out, size_t max) {
    hp_state* s = find_state(module_name);
    if (!s || !out || max == 0) return -1;
    for (hp_entry* e = s->entries; e; e = e->next, idx--) {
        if (idx == 0) { snprintf(out, max, "%s", e->key); return 0; }
    }
    return -1;
}
