/* fat.c — see fat.h. All I/O is one 512-byte sector at a time. */
#include "fat.h"
#include <string.h>
#include <stdio.h>

#define SEC 512
#define ATTR_VOLUME 0x08
#define ATTR_DIR    0x10
#define ATTR_LFN    0x0F
#define ATTR_FILE   0x20

static int rd(fat_fs* fs, uint32_t lba, uint8_t* b) { return fs->dev->read(fs->dev->ctx, lba, 1, b); }
/* A sector is written only if it differs from what the card already
 * holds. The card's smallest unit is one 512-byte sector, so a change
 * of one line or one byte costs exactly the sector it lies in. */
static int wr(fat_fs* fs, uint32_t lba, const uint8_t* b) {
    uint8_t old[SEC];
    if (fs->dev->read(fs->dev->ctx, lba, 1, old) == 0 && memcmp(old, b, SEC) == 0) {
        fs->sectors_same++;
        return 0;
    }
    fs->sectors_written++;
    return fs->dev->write(fs->dev->ctx, lba, 1, b);
}

static uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t le32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void put16(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t* p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }

/* ─── Mount ───────────────────────────────────────────────────────── */

static int is_fat_type(uint8_t t) {
    return t == 0x04 || t == 0x06 || t == 0x0B || t == 0x0C || t == 0x0E;
}

static int mount_at(fat_fs* fs, uint32_t lba) {
    uint8_t b[SEC];
    if (rd(fs, lba, b) != 0) return -1;
    if (b[510] != 0x55 || b[511] != 0xAA) return -1;
    if (le16(b + 11) != SEC) return -1;
    uint32_t spc = b[13], rsvd = le16(b + 14), nfats = b[16];
    uint32_t root_ents = le16(b + 17);
    uint32_t total = le16(b + 19) ? le16(b + 19) : le32(b + 32);
    uint32_t fatsz = le16(b + 22) ? le16(b + 22) : le32(b + 36);
    if (spc == 0 || (spc & (spc - 1)) || nfats == 0 || rsvd == 0 || fatsz == 0) return -1;

    fs->part_lba = lba;
    fs->spc = spc;
    fs->n_fats = nfats;
    fs->fat_sectors = fatsz;
    fs->fat_lba = lba + rsvd;
    fs->root_sectors = (root_ents * 32 + SEC - 1) / SEC;
    fs->root_lba = fs->fat_lba + nfats * fatsz;
    fs->data_lba = fs->root_lba + fs->root_sectors;
    uint32_t used = (fs->data_lba - lba);
    if (total <= used) return -1;
    fs->n_clusters = (total - used) / spc;
    fs->free_hint = 2;
    fs->fsinfo_lba = 0;
    fs->root_cluster = 0;
    if (fs->n_clusters < 4085) return -1;              /* FAT12: not supported */
    if (fs->n_clusters < 65525) {
        fs->bits = 16;
        if (root_ents == 0) return -1;
    } else {
        fs->bits = 32;
        fs->root_cluster = le32(b + 44);
        uint32_t fi = le16(b + 48);
        if (fi && fi != 0xFFFF) fs->fsinfo_lba = lba + fi;
    }
    return 0;
}

/* A GPT disk (its MBR has one entry of type 0xEE, as a card formatted
 * with a GUID partition map on a Mac has): the first partition whose
 * first sector is a FAT volume. *found counts partitions seen. */
static int mount_gpt(fat_fs* fs, int* found) {
    uint8_t h[SEC], b[SEC];
    if (rd(fs, 1, h) != 0 || memcmp(h, "EFI PART", 8) != 0) return -1;
    uint32_t ent_lba = le32(h + 72), n = le32(h + 80), esz = le32(h + 84);
    if (esz < 128 || esz > SEC || (SEC % esz) || n > 256) return -1;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t lba = ent_lba + i * esz / SEC, off = (i * esz) % SEC;
        if (rd(fs, lba, b) != 0) return -1;
        const uint8_t* e = b + off;
        int used = 0;
        for (int j = 0; j < 16; j++) used |= e[j];
        if (!used) continue;
        if (le32(e + 36)) continue;               /* starts past 2 TB: no */
        (*found)++;
        if (mount_at(fs, le32(e + 32)) == 0) return 0;
    }
    return -1;
}

int fat_mount(fat_fs* fs, pi_block_dev* dev) {
    uint8_t b[SEC];
    memset(fs, 0, sizeof(*fs));
    fs->dev = dev;
    if (!dev || !dev->read || rd(fs, 0, b) != 0) return -1;
    if (b[510] != 0x55 || b[511] != 0xAA) return -1;
    /* A partition table? Try each FAT-typed entry, then any other entry
     * whose first sector is a FAT volume (a type set wrongly by a tool),
     * then a GPT behind its protective entry. */
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < 4; i++) {
            const uint8_t* e = b + 446 + i * 16;
            uint32_t lba = le32(e + 8);
            if (!lba || !e[4] || e[4] == 0xEE || e[4] == 0x05 || e[4] == 0x0F) continue;
            if ((pass == 0) != is_fat_type(e[4])) continue;
            if (mount_at(fs, lba) == 0) return 0;
        }
    for (int i = 0; i < 4; i++) {
        int found = 0;
        if (b[446 + i * 16 + 4] == 0xEE && mount_gpt(fs, &found) == 0) return 0;
    }
    /* No table: the volume starts at sector 0. */
    return mount_at(fs, 0);
}

/* What a volume's first sector is, for fat_why. */
static const char* vbr_kind(const uint8_t* v) {
    if (!memcmp(v + 3, "EXFAT   ", 8)) return "exFAT";
    if (!memcmp(v + 3, "NTFS    ", 8)) return "NTFS";
    if (v[510] == 0x55 && v[511] == 0xAA && le16(v + 11) == SEC &&
        (!memcmp(v + 54, "FAT12", 5) || !memcmp(v + 82, "FAT32", 5) || !memcmp(v + 54, "FAT16", 5)))
        return memcmp(v + 54, "FAT12", 5) ? "FAT" : "FAT12";
    return NULL;
}

int fat_why(pi_block_dev* dev, char* out, int max) {
    uint8_t b[SEC], v[SEC];
    fat_fs t;
    if (!out || max <= 0) return -1;
    out[0] = 0;
    if (fat_mount(&t, dev) == 0) {
        snprintf(out, (size_t)max, "FAT%d, %u MB", t.bits,
                 (unsigned)((uint64_t)t.n_clusters * t.spc / 2048));
        return 0;
    }
    if (!dev || !dev->read || dev->read(dev->ctx, 0, 1, b) != 0) {
        snprintf(out, (size_t)max, "the card answered but its first sector could not be read");
        return -1;
    }
    if (b[510] != 0x55 || b[511] != 0xAA) {
        snprintf(out, (size_t)max, "not formatted (no partition table, no volume): format it FAT32");
        return -1;
    }
    const char* k = vbr_kind(b);
    if (k) {
        snprintf(out, (size_t)max, "the card is %s%s", k,
                 !strcmp(k, "FAT") ? " but its volume could not be read" : ": format it FAT32");
        return -1;
    }
    int n = 0;
    char types[40] = "";
    for (int i = 0; i < 4; i++) {
        const uint8_t* e = b + 446 + i * 16;
        if (!e[4]) continue;
        n++;
        size_t l = strlen(types);
        snprintf(types + l, sizeof types - l, "%s%02X", l ? " " : "", e[4]);
        if (e[4] == 0xEE) {
            snprintf(out, (size_t)max, "GPT partitions, none FAT: format it FAT32 (MBR)");
            return -1;
        }
        if (dev->read(dev->ctx, le32(e + 8), 1, v) == 0 && (k = vbr_kind(v)) != NULL) {
            if (!strcmp(k, "FAT"))
                snprintf(out, (size_t)max, "partition %d is FAT but could not be read", i + 1);
            else
                snprintf(out, (size_t)max, "the card is %s (partition %d): format it FAT32", k, i + 1);
            return -1;
        }
    }
    if (n) snprintf(out, (size_t)max, "no FAT partition (types %s): format it FAT32", types);
    else snprintf(out, (size_t)max, "an empty partition table: format it FAT32");
    return -1;
}

/* ─── FAT entries ─────────────────────────────────────────────────── */

static int is_eoc(fat_fs* fs, uint32_t c) {
    return fs->bits == 16 ? c >= 0xFFF8 : c >= 0x0FFFFFF8;
}
static uint32_t eoc(fat_fs* fs) { return fs->bits == 16 ? 0xFFFF : 0x0FFFFFFF; }
static int valid(fat_fs* fs, uint32_t c) { return c >= 2 && c < fs->n_clusters + 2; }

/* The FAT sector last read. Following a file's chain reads the same
 * sector for many clusters in a row, so it is kept; fat_set keeps it
 * up to date. */
static const fat_fs* g_fatc_fs;
static uint32_t      g_fatc_lba;
static uint8_t       g_fatc[SEC];

static int fat_get(fat_fs* fs, uint32_t c, uint32_t* out) {
    uint32_t off = c * (fs->bits == 16 ? 2 : 4);
    uint32_t lba = fs->fat_lba + off / SEC;
    if (g_fatc_fs != fs || g_fatc_lba != lba) {
        g_fatc_fs = NULL;
        if (rd(fs, lba, g_fatc) != 0) return -1;
        g_fatc_fs = fs; g_fatc_lba = lba;
    }
    *out = fs->bits == 16 ? le16(g_fatc + off % SEC) : (le32(g_fatc + off % SEC) & 0x0FFFFFFF);
    return 0;
}

static int fat_set(fat_fs* fs, uint32_t c, uint32_t v) {
    uint8_t b[SEC];
    uint32_t off = c * (fs->bits == 16 ? 2 : 4);
    for (uint32_t f = 0; f < fs->n_fats; f++) {
        uint32_t lba = fs->fat_lba + f * fs->fat_sectors + off / SEC;
        if (rd(fs, lba, b) != 0) return -1;
        uint32_t old = fs->bits == 16 ? le16(b + off % SEC) : le32(b + off % SEC);
        if (fs->bits == 16) put16(b + off % SEC, v);
        else put32(b + off % SEC, (le32(b + off % SEC) & 0xF0000000) | (v & 0x0FFFFFFF));
        uint32_t now = fs->bits == 16 ? le16(b + off % SEC) : le32(b + off % SEC);
        if (now == old) { fs->sectors_same++; continue; }   /* just read: no need to compare again */
        if (g_fatc_fs == fs && g_fatc_lba == lba) g_fatc_fs = NULL;
        fs->sectors_written++;
        if (fs->dev->write(fs->dev->ctx, lba, 1, b) != 0) return -1;
    }
    return 0;
}

/* FAT32 keeps a free-cluster count in the FSInfo sector. Keep it right
 * when it is valid; leave it alone when it is already "unknown". The
 * change is gathered while a file is written (fs->fsinfo_delta) and
 * written once at the end (fsinfo_flush). */
static void fsinfo_adjust(fat_fs* fs, int delta, uint32_t next_free) {
    uint8_t b[SEC];
    if (!fs->fsinfo_lba || rd(fs, fs->fsinfo_lba, b) != 0) return;
    if (le32(b) != 0x41615252 || le32(b + 484) != 0x61417272) return;
    uint32_t n = le32(b + 488);
    if (n != 0xFFFFFFFF && n <= fs->n_clusters) put32(b + 488, (uint32_t)((int)n + delta));
    put32(b + 492, next_free);
    wr(fs, fs->fsinfo_lba, b);
}

/* Find a free cluster, mark it end-of-chain, and return it (0 if full). */
static uint32_t alloc_cluster(fat_fs* fs) {
    uint8_t b[SEC];
    uint32_t per = SEC / (fs->bits == 16 ? 2 : 4);
    uint32_t total = fs->n_clusters + 2;
    uint32_t c = fs->free_hint < 2 ? 2 : fs->free_hint;
    uint32_t loaded = 0xFFFFFFFF;
    for (uint32_t n = 0; n < fs->n_clusters; n++, c++) {
        if (c >= total) c = 2;
        uint32_t sec = c / per;
        if (sec != loaded) {
            if (rd(fs, fs->fat_lba + sec, b) != 0) return 0;
            loaded = sec;
        }
        uint32_t v = fs->bits == 16 ? le16(b + (c % per) * 2)
                                    : (le32(b + (c % per) * 4) & 0x0FFFFFFF);
        if (v == 0) {
            if (fat_set(fs, c, eoc(fs)) != 0) return 0;
            fs->free_hint = c + 1;
            fs->fsinfo_delta--;
            return c;
        }
    }
    return 0;
}

static int free_chain(fat_fs* fs, uint32_t c) {
    uint32_t guard = fs->n_clusters + 2;
    int freed = 0;
    while (valid(fs, c) && guard--) {
        uint32_t next;
        if (fat_get(fs, c, &next) != 0 || fat_set(fs, c, 0) != 0) return -1;
        if (c < fs->free_hint) fs->free_hint = c;
        freed++;
        c = next;
    }
    fs->fsinfo_delta += freed;
    return 0;
}

static void fsinfo_flush(fat_fs* fs) {
    if (fs->fsinfo_delta) fsinfo_adjust(fs, fs->fsinfo_delta, fs->free_hint);
    fs->fsinfo_delta = 0;
}

static uint32_t cluster_lba(fat_fs* fs, uint32_t c) { return fs->data_lba + (c - 2) * fs->spc; }

/* ─── Directories ─────────────────────────────────────────────────── */

/* A directory is the FAT16 fixed root (cluster 0) or a cluster chain. */
typedef struct {
    fat_fs*  fs;
    uint32_t first;     /* 0 = FAT16 root */
    uint32_t cluster;   /* current cluster (chain) */
    uint32_t sec;       /* sector index within root / within cluster */
    uint32_t hops;      /* clusters followed: a chain longer than the disk loops */
    uint32_t lba;       /* current sector */
    int      idx;       /* entry within the sector */
    uint8_t  buf[SEC];
} dir_it;

static int dir_load(dir_it* d) {
    fat_fs* fs = d->fs;
    if (d->first == 0) {
        if (d->sec >= fs->root_sectors) return 1;
        d->lba = fs->root_lba + d->sec;
    } else {
        if (!valid(fs, d->cluster)) return 1;
        d->lba = cluster_lba(fs, d->cluster) + d->sec;
    }
    return rd(fs, d->lba, d->buf) != 0 ? -1 : 0;
}

static int dir_open(dir_it* d, fat_fs* fs, uint32_t first) {
    d->fs = fs; d->first = first; d->cluster = first; d->sec = 0; d->idx = 0; d->hops = 0;
    return dir_load(d);
}

/* Advance to the next entry. 0 ok, 1 end of directory, -1 error. */
static int dir_next(dir_it* d) {
    fat_fs* fs = d->fs;
    if (++d->idx < SEC / 32) return 0;
    d->idx = 0;
    d->sec++;
    if (d->first != 0 && d->sec >= fs->spc) {
        uint32_t next;
        if (fat_get(fs, d->cluster, &next) != 0) return -1;
        if (is_eoc(fs, next) || !valid(fs, next)) return 1;
        /* a directory's chain that loops (a damaged or crafted card) would
         * be walked for ever, at boot: stop after as many clusters as the
         * disk has, as file reads do */
        if (++d->hops > fs->n_clusters + 2) return -1;
        d->cluster = next;
        d->sec = 0;
    }
    return dir_load(d);
}

static uint8_t* dir_ent(dir_it* d) { return d->buf + d->idx * 32; }

/* "terminal.nb" -> "TERMINAL" "NB " (11 bytes). Returns -1 if it is not
 * a valid 8.3 name. */
static int to_83(const char* name, uint8_t out[11]) {
    memset(out, ' ', 11);
    int i = 0, o = 0;
    for (; name[i] && name[i] != '.'; i++) {
        if (o >= 8) return -1;
        char c = name[i];
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        out[o++] = (uint8_t)c;
    }
    if (o == 0) return -1;
    if (name[i] == '.') {
        i++;
        for (o = 8; name[i]; i++) {
            if (o >= 11 || name[i] == '.') return -1;
            char c = name[i];
            if (c >= 'a' && c <= 'z') c = (char)(c - 32);
            out[o++] = (uint8_t)c;
        }
    }
    return 0;
}

static void from_83(const uint8_t* e, char out[13]) {
    int o = 0;
    for (int i = 0; i < 8 && e[i] != ' '; i++) out[o++] = (char)e[i];
    if (e[8] != ' ') {
        out[o++] = '.';
        for (int i = 8; i < 11 && e[i] != ' '; i++) out[o++] = (char)e[i];
    }
    out[o] = 0;
}

static uint32_t ent_cluster(fat_fs* fs, const uint8_t* e) {
    uint32_t c = le16(e + 26);
    if (fs->bits == 32) c |= (uint32_t)le16(e + 20) << 16;
    return c;
}

static int is_real(const uint8_t* e) {
    return e[0] != 0xE5 && (e[11] & ATTR_LFN) != ATTR_LFN && !(e[11] & ATTR_VOLUME);
}

/* Find an entry by 8.3 name. On success d is positioned on it. */
static int dir_find(dir_it* d, fat_fs* fs, uint32_t first, const uint8_t n83[11]) {
    int rc = dir_open(d, fs, first);
    while (rc == 0) {
        uint8_t* e = dir_ent(d);
        if (e[0] == 0) return 1;
        if (is_real(e) && memcmp(e, n83, 11) == 0) return 0;
        rc = dir_next(d);
    }
    return rc;
}

/* Position d on a free entry, growing the directory if it is full. */
static int dir_free_slot(dir_it* d, fat_fs* fs, uint32_t first) {
    int rc = dir_open(d, fs, first);
    while (rc == 0) {
        uint8_t* e = dir_ent(d);
        if (e[0] == 0 || e[0] == 0xE5) return 0;
        rc = dir_next(d);
    }
    if (rc < 0 || first == 0) return -1;            /* FAT16 root cannot grow */
    /* d->cluster is the last cluster of the chain: append a zeroed one. */
    uint32_t nc = alloc_cluster(fs);
    if (!nc) return -1;
    uint8_t z[SEC];
    memset(z, 0, SEC);
    for (uint32_t s = 0; s < fs->spc; s++)
        if (wr(fs, cluster_lba(fs, nc) + s, z) != 0) return -1;
    if (fat_set(fs, d->cluster, nc) != 0) return -1;
    d->cluster = nc; d->sec = 0; d->idx = 0;
    return dir_load(d);
}

static uint32_t root_first(fat_fs* fs) { return fs->bits == 32 ? fs->root_cluster : 0; }

/* Resolve "" (root) or a first-level directory name to its first
 * cluster. Returns 0 ok, 1 not found, -1 error. */
static int resolve_dir(fat_fs* fs, const char* dir, uint32_t* first) {
    *first = root_first(fs);
    if (!dir || !dir[0]) return 0;
    uint8_t n[11];
    dir_it d;
    if (to_83(dir, n) != 0) return -1;
    int rc = dir_find(&d, fs, *first, n);
    if (rc != 0) return rc;
    if (!(dir_ent(&d)[11] & ATTR_DIR)) return -1;
    *first = ent_cluster(fs, dir_ent(&d));
    return valid(fs, *first) ? 0 : -1;
}

static void new_entry(fat_fs* fs, uint8_t* e, const uint8_t n83[11],
                      uint8_t attr, uint32_t cluster, uint32_t size) {
    memset(e, 0, 32);
    memcpy(e, n83, 11);
    e[11] = attr;
    put16(e + 16, 0x0021);          /* created 1980-01-01 */
    put16(e + 18, 0x0021);
    put16(e + 24, 0x0021);          /* modified */
    put16(e + 26, cluster & 0xFFFF);
    if (fs->bits == 32) put16(e + 20, cluster >> 16);
    put32(e + 28, size);
}

static int make_dir(fat_fs* fs, const char* dir, uint32_t* first) {
    uint8_t n[11], z[SEC];
    dir_it d;
    if (to_83(dir, n) != 0) return -1;
    uint32_t c = alloc_cluster(fs);
    if (!c) return -1;
    memset(z, 0, SEC);
    for (uint32_t s = 1; s < fs->spc; s++)
        if (wr(fs, cluster_lba(fs, c) + s, z) != 0) return -1;
    new_entry(fs, z,      (const uint8_t*)".          ", ATTR_DIR, c, 0);
    new_entry(fs, z + 32, (const uint8_t*)"..         ", ATTR_DIR, 0, 0);
    if (wr(fs, cluster_lba(fs, c), z) != 0) return -1;
    if (dir_free_slot(&d, fs, root_first(fs)) != 0) { free_chain(fs, c); return -1; }
    new_entry(fs, dir_ent(&d), n, ATTR_DIR, c, 0);
    if (wr(fs, d.lba, d.buf) != 0) return -1;
    *first = c;
    return 0;
}

/* ─── Public API ──────────────────────────────────────────────────── */

int fat_list(fat_fs* fs, const char* dir, fat_list_cb cb, void* user) {
    uint32_t first;
    dir_it d;
    if (resolve_dir(fs, dir, &first) != 0) return -1;
    int rc = dir_open(&d, fs, first);
    while (rc == 0) {
        uint8_t* e = dir_ent(&d);
        if (e[0] == 0) break;
        if (is_real(e) && !(e[11] & ATTR_DIR)) {
            char name[13];
            from_83(e, name);
            if (cb(user, name, le32(e + 28))) break;
        }
        rc = dir_next(&d);
    }
    return rc < 0 ? -1 : 0;
}

int fat_list_all(fat_fs* fs, const char* dir, fat_list_all_cb cb, void* user) {
    uint32_t first;
    dir_it d;
    if (resolve_dir(fs, dir, &first) != 0) return -1;
    int rc = dir_open(&d, fs, first);
    while (rc == 0) {
        uint8_t* e = dir_ent(&d);
        if (e[0] == 0) break;
        if (is_real(e) && e[0] != '.') {
            char name[13];
            from_83(e, name);
            if (cb(user, name, le32(e + 28), (e[11] & ATTR_DIR) != 0)) break;
        }
        rc = dir_next(&d);
    }
    return rc < 0 ? -1 : 0;
}

int fat_exists(fat_fs* fs, const char* dir, const char* name) {
    uint32_t first;
    uint8_t n[11];
    dir_it d;
    if (to_83(name, n) != 0 || resolve_dir(fs, dir, &first) != 0) return 0;
    return dir_find(&d, fs, first, n) == 0;
}

int fat_read(fat_fs* fs, const char* dir, const char* name,
             uint8_t* buf, uint32_t max, uint32_t* len) {
    uint32_t first;
    uint8_t n[11], sec[SEC];
    dir_it d;
    if (to_83(name, n) != 0 || resolve_dir(fs, dir, &first) != 0) return -1;
    if (dir_find(&d, fs, first, n) != 0) return -1;
    uint32_t size = le32(dir_ent(&d) + 28);
    uint32_t c = ent_cluster(fs, dir_ent(&d));
    if (size > max) return -2;
    uint32_t done = 0, guard = fs->n_clusters + 2;
    while (done < size && valid(fs, c) && guard--) {
        /* A run of clusters that follow each other on the card is read
         * with one request; only the last partial sector goes through
         * the sector buffer. */
        uint32_t run = 1, next;
        if (fat_get(fs, c, &next) != 0) return -1;
        while (valid(fs, next) && next == c + run && (run + 1) * fs->spc * SEC <= 64u * 1024) {
            run++;
            if (fat_get(fs, next, &next) != 0) return -1;
        }
        uint32_t secs = run * fs->spc;
        uint32_t whole = (size - done) / SEC;
        if (whole > secs) whole = secs;
        if (whole && fs->dev->read(fs->dev->ctx, cluster_lba(fs, c), whole, buf + done) != 0)
            return -1;
        done += whole * SEC;
        if (whole < secs && done < size) {
            if (rd(fs, cluster_lba(fs, c) + whole, sec) != 0) return -1;
            uint32_t n2 = size - done < SEC ? size - done : SEC;
            memcpy(buf + done, sec, n2);
            done += n2;
        }
        c = next;
    }
    if (done != size) return -1;
    *len = size;
    return 0;
}

/* Part of a file: n bytes from byte `off` into buf; *got is how many
 * there were (fewer at the end of the file). Its size goes to *size if
 * size is not NULL. Only the clusters before `off` are walked in the
 * FAT and only the sectors holding the range are read, so a file of any
 * size costs what is asked for. 0, or -1 if missing or unreadable. */
int fat_read_at(fat_fs* fs, const char* dir, const char* name, uint32_t off,
                uint8_t* buf, uint32_t n, uint32_t* got, uint32_t* size) {
    uint32_t first;
    uint8_t n83[11], sec[SEC];
    dir_it d;
    if (got) *got = 0;
    if (to_83(name, n83) != 0 || resolve_dir(fs, dir, &first) != 0) return -1;
    if (dir_find(&d, fs, first, n83) != 0) return -1;
    uint32_t fsize = le32(dir_ent(&d) + 28);
    uint32_t c = ent_cluster(fs, dir_ent(&d));
    if (size) *size = fsize;
    if (off >= fsize || n == 0) return 0;
    if (n > fsize - off) n = fsize - off;
    uint32_t csize = fs->spc * SEC, guard = fs->n_clusters + 2;
    /* the cluster that holds `off` */
    for (uint32_t skip = off / csize; skip > 0; skip--) {
        uint32_t next;
        if (!valid(fs, c) || !guard-- || fat_get(fs, c, &next) != 0) return -1;
        c = next;
    }
    uint32_t pos = off % csize, done = 0;
    while (done < n) {
        if (!valid(fs, c) || !guard--) return -1;
        uint32_t lba = cluster_lba(fs, c) + pos / SEC;
        uint32_t in = pos % SEC;
        if (in == 0 && n - done >= SEC) {
            /* whole sectors straight into buf, up to the cluster's end */
            uint32_t secs = (csize - pos) / SEC, want = (n - done) / SEC;
            if (want < secs) secs = want;
            if (fs->dev->read(fs->dev->ctx, lba, secs, buf + done) != 0) return -1;
            done += secs * SEC;
            pos += secs * SEC;
        } else {
            if (rd(fs, lba, sec) != 0) return -1;
            uint32_t k = SEC - in;
            if (k > n - done) k = n - done;
            memcpy(buf + done, sec + in, k);
            done += k;
            pos += k;
        }
        if (pos >= csize && done < n) {
            uint32_t next;
            if (fat_get(fs, c, &next) != 0) return -1;
            c = next;
            pos = 0;
        }
    }
    if (got) *got = done;
    return 0;
}

static int fat_write_1(fat_fs* fs, const char* dir, const char* name,
                       const uint8_t* data, uint32_t len);
int fat_write(fat_fs* fs, const char* dir, const char* name,
              const uint8_t* data, uint32_t len) {
    int rc = fat_write_1(fs, dir, name, data, len);
    fsinfo_flush(fs);
    return rc;
}

static int fat_write_1(fat_fs* fs, const char* dir, const char* name,
                       const uint8_t* data, uint32_t len) {
    uint32_t dfirst;
    uint8_t n[11], sec[SEC];
    dir_it d;
    if (!fs->dev->write || to_83(name, n) != 0) return -1;

    int rc = resolve_dir(fs, dir, &dfirst);
    if (rc == 1) rc = make_dir(fs, dir, &dfirst);
    if (rc != 0) return -1;

    rc = dir_find(&d, fs, dfirst, n);
    if (rc < 0) return -1;
    if (rc == 1) {
        if (dir_free_slot(&d, fs, dfirst) != 0) return -1;
        new_entry(fs, dir_ent(&d), n, ATTR_FILE, 0, 0);
        if (wr(fs, d.lba, d.buf) != 0) return -1;
    } else if (dir_ent(&d)[11] & ATTR_DIR) {
        return -1;
    }

    /* Lay the data over the existing chain, extending it as needed. */
    uint32_t csize = fs->spc * SEC;
    uint32_t need = (len + csize - 1) / csize;
    uint32_t head = ent_cluster(fs, dir_ent(&d));
    if (!valid(fs, head)) head = 0;
    uint32_t c = head, prev = 0, done = 0;
    for (uint32_t i = 0; i < need; i++) {
        if (!valid(fs, c)) {
            c = alloc_cluster(fs);
            if (!c) return -1;
            if (prev) { if (fat_set(fs, prev, c) != 0) return -1; }
            else head = c;
        }
        for (uint32_t s = 0; s < fs->spc; s++) {
            uint32_t n2 = len - done < SEC ? len - done : SEC;
            if (n2 < SEC) memset(sec, 0, SEC);
            if (n2) memcpy(sec, data + done, n2);
            if (wr(fs, cluster_lba(fs, c) + s, sec) != 0) return -1;
            done += n2;
        }
        prev = c;
        uint32_t next;
        if (fat_get(fs, c, &next) != 0) return -1;
        c = is_eoc(fs, next) ? 0 : next;
    }
    /* Cut the chain after the last cluster used and free the rest. */
    if (prev) {
        if (fat_set(fs, prev, eoc(fs)) != 0) return -1;
        if (valid(fs, c) && free_chain(fs, c) != 0) return -1;
    } else if (head) {
        if (free_chain(fs, head) != 0) return -1;
        head = 0;
    }

    /* The directory sector may have been written since we read it only if
     * the directory itself grew, which re-positions d; re-read to be safe. */
    if (rd(fs, d.lba, d.buf) != 0) return -1;
    uint8_t* e = dir_ent(&d);
    put16(e + 26, head & 0xFFFF);
    if (fs->bits == 32) put16(e + 20, head >> 16);
    put32(e + 28, len);
    return wr(fs, d.lba, d.buf);
}

/* Overwrite n bytes of a file from byte off, inside its present size
 * (a file never grows here). Partial sectors are read first; a sector
 * that does not change is not written (wr). 0, or -1. */
int fat_write_at(fat_fs* fs, const char* dir, const char* name, uint32_t off,
                 const uint8_t* data, uint32_t n) {
    uint32_t first;
    uint8_t n83[11], sec[SEC];
    dir_it d;
    if (!fs->dev->write || to_83(name, n83) != 0 || resolve_dir(fs, dir, &first) != 0) return -1;
    if (dir_find(&d, fs, first, n83) != 0) return -1;
    uint32_t fsize = le32(dir_ent(&d) + 28);
    uint32_t c = ent_cluster(fs, dir_ent(&d));
    if (off > fsize || n > fsize - off) return -1;
    if (n == 0) return 0;
    uint32_t csize = fs->spc * SEC, guard = fs->n_clusters + 2;
    for (uint32_t skip = off / csize; skip > 0; skip--) {
        uint32_t next;
        if (!valid(fs, c) || !guard-- || fat_get(fs, c, &next) != 0) return -1;
        c = next;
    }
    uint32_t pos = off % csize, done = 0;
    while (done < n) {
        if (!valid(fs, c) || !guard--) return -1;
        uint32_t lba = cluster_lba(fs, c) + pos / SEC, in = pos % SEC;
        uint32_t k = SEC - in;
        if (k > n - done) k = n - done;
        if (k < SEC && rd(fs, lba, sec) != 0) return -1;
        memcpy(sec + in, data + done, k);
        if (wr(fs, lba, sec) != 0) return -1;
        done += k;
        pos += k;
        if (pos >= csize && done < n) {
            uint32_t next;
            if (fat_get(fs, c, &next) != 0) return -1;
            c = next;
            pos = 0;
        }
    }
    return 0;
}

static int fat_append_1(fat_fs* fs, const char* dir, const char* name,
                        const uint8_t* data, uint32_t len) {
    uint32_t dfirst;
    uint8_t n[11], sec[SEC];
    dir_it d;
    if (!fs->dev->write || to_83(name, n) != 0) return -1;
    int rc = resolve_dir(fs, dir, &dfirst);
    if (rc == 1) rc = make_dir(fs, dir, &dfirst);
    if (rc != 0) return -1;
    rc = dir_find(&d, fs, dfirst, n);
    if (rc < 0) return -1;
    if (rc == 1) {
        if (dir_free_slot(&d, fs, dfirst) != 0) return -1;
        new_entry(fs, dir_ent(&d), n, ATTR_FILE, 0, 0);
        if (wr(fs, d.lba, d.buf) != 0) return -1;
    } else if (dir_ent(&d)[11] & ATTR_DIR) {
        return -1;
    }
    if (len == 0) return 0;
    uint32_t size = le32(dir_ent(&d) + 28);
    if (size + len < size) return -1;                 /* past 4 GB */
    uint32_t csize = fs->spc * SEC;
    uint32_t head = ent_cluster(fs, dir_ent(&d));
    if (!valid(fs, head)) head = 0;
    /* the cluster that holds byte `size` (the end), walking the chain */
    uint32_t c = head, prev = 0, at = 0;              /* at: c's first byte */
    while (c && at + csize <= size) {
        uint32_t next;
        if (fat_get(fs, c, &next) != 0) return -1;
        prev = c;
        at += csize;
        c = is_eoc(fs, next) || !valid(fs, next) ? 0 : next;
    }
    uint32_t pos = size, done = 0;
    while (done < len) {
        if (!c) {
            c = alloc_cluster(fs);
            if (!c) return -1;
            if (prev) { if (fat_set(fs, prev, c) != 0) return -1; }
            else head = c;
            at = pos - pos % csize;
        }
        uint32_t s = (pos - at) / SEC, o = pos % SEC;
        uint32_t lba = cluster_lba(fs, c) + s;
        uint32_t n2 = SEC - o < len - done ? SEC - o : len - done;
        if (o || n2 < SEC) { if (o) { if (rd(fs, lba, sec) != 0) return -1; } else memset(sec, 0, SEC); }
        memcpy(sec + o, data + done, n2);
        if (wr(fs, lba, sec) != 0) return -1;
        done += n2;
        pos += n2;
        if (pos - at >= csize) {                      /* the cluster is full */
            uint32_t next;
            if (fat_get(fs, c, &next) != 0) return -1;
            prev = c;
            at += csize;
            c = is_eoc(fs, next) || !valid(fs, next) ? 0 : next;
        }
    }
    if (rd(fs, d.lba, d.buf) != 0) return -1;
    uint8_t* e = dir_ent(&d);
    put16(e + 26, head & 0xFFFF);
    if (fs->bits == 32) put16(e + 20, head >> 16);
    put32(e + 28, pos);
    return wr(fs, d.lba, d.buf);
}

int fat_append(fat_fs* fs, const char* dir, const char* name,
               const uint8_t* data, uint32_t len) {
    int rc = fat_append_1(fs, dir, name, data, len);
    fsinfo_flush(fs);
    return rc;
}

/* The checksum of a short name that its long-name entries carry. */
static uint8_t lfn_sum(const uint8_t* n83) {
    uint8_t s = 0;
    for (int i = 0; i < 11; i++) s = (uint8_t)(((s & 1) << 7) + (s >> 1) + n83[i]);
    return s;
}

int fat_delete(fat_fs* fs, const char* dir, const char* name) {
    uint32_t first;
    uint8_t n[11];
    dir_it d;
    if (!fs->dev->write || to_83(name, n) != 0 || resolve_dir(fs, dir, &first) != 0) return -1;
    /* Walk the directory, remembering where the run of long-name entries
     * just before each entry lies (they may cross a sector). */
    struct { uint32_t lba; int idx; } lfn[20];
    int n_lfn = 0;
    int rc = dir_open(&d, fs, first);
    while (rc == 0) {
        uint8_t* e = dir_ent(&d);
        if (e[0] == 0) return -1;
        if (e[0] != 0xE5 && (e[11] & ATTR_LFN) == ATTR_LFN) {
            if (n_lfn < 20) { lfn[n_lfn].lba = d.lba; lfn[n_lfn].idx = d.idx; n_lfn++; }
        } else if (is_real(e) && memcmp(e, n, 11) == 0) {
            if (e[11] & ATTR_DIR) return -1;
            uint32_t c = ent_cluster(fs, e);
            uint8_t sum = lfn_sum(e);
            e[0] = 0xE5;
            if (wr(fs, d.lba, d.buf) != 0) return -1;
            for (int i = 0; i < n_lfn; i++) {
                uint8_t b[SEC];
                if (rd(fs, lfn[i].lba, b) != 0) return -1;
                uint8_t* l = b + lfn[i].idx * 32;
                if ((l[11] & ATTR_LFN) != ATTR_LFN || l[13] != sum) continue;
                l[0] = 0xE5;
                if (wr(fs, lfn[i].lba, b) != 0) return -1;
            }
            int r = valid(fs, c) ? free_chain(fs, c) : 0;
            fsinfo_flush(fs);
            return r;
        } else {
            n_lfn = 0;
        }
        rc = dir_next(&d);
    }
    return -1;
}
