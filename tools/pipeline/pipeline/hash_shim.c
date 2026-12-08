/* hash_shim.c — pipeline-land stand-in for hash.nb (the substrate's
 * FNV-1a hash and integer-keyed hashmap module).
 *
 * On the real NEos substrate, these come from hash.nb loaded into the
 * kernel. Off-device, the pipeline links against this shim instead.
 *
 * API mirrored from nb-catalog-v2.json:
 *   hash_init() — must be called once at program start
 *   hash_str(addr) → i32       null-terminated string FNV-1a (NB convention)
 *   hash_i32(key) → i32        identity-ish wrap of i32 key
 *   map_new(cap) → id          fresh map handle
 *   map_set(id, key, val)
 *   map_get(id, key) → val (0 if missing)
 *   map_has(id, key) → 1/0
 *   map_del(id, key)
 *   map_count(id) → i32
 *   map_clear(id)
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define MAX_MAPS    256
#define INIT_CAP    16

typedef struct {
    int  used;          /* 1 if slot occupied */
    int  key;
    int  val;
} entry_t;

typedef struct {
    entry_t *entries;
    int      cap;
    int      count;
} map_t;

static map_t g_maps[MAX_MAPS];
static int   g_map_count = 0;

void hash_init(void) {
    g_map_count = 0;
    for (int i = 0; i < MAX_MAPS; i++) {
        g_maps[i].entries = NULL;
        g_maps[i].cap = 0;
        g_maps[i].count = 0;
    }
}

int hash_str(int addr) {
    unsigned int h = 2166136261u;
    const unsigned char *p = (const unsigned char *)(uintptr_t)addr;
    while (*p) {
        h ^= *p++;
        h *= 16777619u;
    }
    return (int)h;
}

int hash_i32(int key) {
    /* simple integer mix, FNV-style */
    unsigned int x = (unsigned int)key;
    x ^= x >> 16;
    x *= 0x85ebca6b;
    x ^= x >> 13;
    x *= 0xc2b2ae35;
    x ^= x >> 16;
    return (int)x;
}

int map_new(int cap) {
    if (g_map_count >= MAX_MAPS) return -1;
    int id = g_map_count++;
    if (cap < INIT_CAP) cap = INIT_CAP;
    /* round to power of 2 for cheap mod */
    int p = 1;
    while (p < cap) p <<= 1;
    g_maps[id].cap = p;
    g_maps[id].count = 0;
    g_maps[id].entries = (entry_t*)calloc(p, sizeof(entry_t));
    return id;
}

static int find_slot(map_t *m, int key) {
    unsigned int h = (unsigned int)hash_i32(key);
    int mask = m->cap - 1;
    int i = h & mask;
    /* linear probing */
    for (int k = 0; k < m->cap; k++) {
        int idx = (i + k) & mask;
        if (!m->entries[idx].used || m->entries[idx].key == key) return idx;
    }
    return -1;
}

void map_set(int id, int key, int val) {
    if (id < 0 || id >= g_map_count) return;
    map_t *m = &g_maps[id];
    if (m->count * 2 >= m->cap) {
        /* grow: rehash into a new table 2x size */
        int old_cap = m->cap;
        entry_t *old = m->entries;
        int new_cap = m->cap * 2;
        m->entries = (entry_t*)calloc(new_cap, sizeof(entry_t));
        m->cap = new_cap;
        m->count = 0;
        for (int i = 0; i < old_cap; i++) {
            if (old[i].used) {
                map_set(id, old[i].key, old[i].val);
            }
        }
        free(old);
    }
    int slot = find_slot(m, key);
    if (slot < 0) return;
    if (!m->entries[slot].used) {
        m->entries[slot].used = 1;
        m->entries[slot].key  = key;
        m->count++;
    }
    m->entries[slot].val = val;
}

int map_get(int id, int key) {
    if (id < 0 || id >= g_map_count) return 0;
    map_t *m = &g_maps[id];
    if (m->cap == 0) return 0;
    int slot = find_slot(m, key);
    if (slot < 0 || !m->entries[slot].used) return 0;
    return m->entries[slot].val;
}

int map_has(int id, int key) {
    if (id < 0 || id >= g_map_count) return 0;
    map_t *m = &g_maps[id];
    if (m->cap == 0) return 0;
    int slot = find_slot(m, key);
    return (slot >= 0 && m->entries[slot].used) ? 1 : 0;
}

void map_del(int id, int key) {
    if (id < 0 || id >= g_map_count) return;
    map_t *m = &g_maps[id];
    if (m->cap == 0) return;
    int slot = find_slot(m, key);
    if (slot < 0 || !m->entries[slot].used) return;
    m->entries[slot].used = 0;
    m->count--;
    /* re-insert any subsequent keys in the same probe chain */
    int mask = m->cap - 1;
    int next = (slot + 1) & mask;
    while (m->entries[next].used) {
        int k = m->entries[next].key;
        int v = m->entries[next].val;
        m->entries[next].used = 0;
        m->count--;
        map_set(id, k, v);
        next = (next + 1) & mask;
    }
}

int map_count(int id) {
    if (id < 0 || id >= g_map_count) return 0;
    return g_maps[id].count;
}

void map_clear(int id) {
    if (id < 0 || id >= g_map_count) return;
    map_t *m = &g_maps[id];
    for (int i = 0; i < m->cap; i++) m->entries[i].used = 0;
    m->count = 0;
}
