/* nb_interp.c — direct interpreter for NB bytecode.
 *
 * Bytecode opcodes (matching nb_emit_bytecode.c):
 *   1=push  2=pushf 3=get  4=set  5=tee  6=drop  7=dup
 *   10=add 11=sub  12=mul  13=div 14=mod
 *   20=eq  21=ne   22=lt   23=gt  24=le   25=ge   26=eqz
 *   30=and 31=or   32=xor  33=shl 34=shr
 *   40=load 41=store 42=load8 43=store8
 *   50=if  51=else 52=end  53=block 54=loop
 *   55=branch 56=jump 57=call 58=return
 *   60=fadd 61=fsub 62=fmul 63=fdiv 64=fneg
 *   65=i2f  66=f2i  67=fload 68=fstore
 *   70=feq  71=fne  72=flt   73=fgt 74=fle 75=fge
 *
 * Most opcodes are bare bytes; push/pushf/get/set/tee/branch/jump/call
 * carry a 4-byte little-endian arg.
 */

#include "nb_interp.h"
#include "nb_interp_priv.h"
#include "nb_native.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ─── Vec helper ──────────────────────────────────────────────────────── */

typedef struct { size_t len, cap, elem; } vec_hdr;
static void* vec_new(size_t e) {
    vec_hdr* h = calloc(1, sizeof(vec_hdr) + e * 8);
    if (!h) return NULL;
    h->cap = 8; h->elem = e;
    return (char*)(h + 1);
}
static vec_hdr* vh(void* v) { return ((vec_hdr*)v) - 1; }
static size_t vlen(void* v) { return v ? vh(v)->len : 0; }
static void* vpush(void* v, void* e) {
    if (!v) return NULL;
    vec_hdr* h = vh(v);
    if (h->len == h->cap) {
        size_t nc = h->cap * 2;
        vec_hdr* nh = realloc(h, sizeof(vec_hdr) + h->elem * nc);
        if (!nh) return NULL;
        nh->cap = nc; h = nh; v = (char*)(h + 1);
    }
    memcpy((char*)v + h->len * h->elem, e, h->elem);
    h->len++;
    return v;
}
static void vfree(void* v) { if (v) free(vh(v)); }

/* The linked program (struct nb_program, pfunc, phost) and the
 * execution context are in nb_interp_priv.h. */

static void apply_data(struct nb_program* p);

/* Default memory size: one 64 KB page of address space. */
#define NB_DEFAULT_MEMORY_PAGES 1
#define NB_PAGE_SIZE            65536
/* Most a module's memory may reach, declared or grown (1024 pages = 64 MB). */
#define NB_MAX_PAGES            1024
/* What is held is counted in granules: a module holds what it touched,
 * rounded up to 4 KB, not whole 64 KB pages. */
#define NB_GRANULE              4096u
#define G_UP(x)   (((size_t)(x) + NB_GRANULE - 1) & ~(size_t)(NB_GRANULE - 1))
#define G_DOWN(x) ((size_t)(x) & ~(size_t)(NB_GRANULE - 1))
/* The top of the declared memory: the string constants (8 KB area) and
 * the bridge (16 KB), nb_parse.c and shell_host.c. */
#define NB_TOP_AREA             24576u
#define NB_BRIDGE_AREA          16384u

/* The device's room, asked before memory is grown (nb_set_mem_room). */
static int (*g_mem_room)(size_t add);
void nb_set_mem_room(int (*fn)(size_t add)) { g_mem_room = fn; }

/* The most pages this module may have, and whether `add` more fit its
 * shared pool (nb_program_set_mem_limits). */
static int max_pages_of(const nb_program* p) {
    return p->max_pages > 0 && p->max_pages < NB_MAX_PAGES ? p->max_pages : NB_MAX_PAGES;
}
static int pool_fits(const nb_program* p, int add) {
    return !p->pool || p->pool->used + add <= p->pool->max;
}

static void note_held(nb_program* p) {
    p->hi_off = (int64_t)((intptr_t)p->hi_mem - (intptr_t)p->memory) - (int64_t)p->hi_lo;
    size_t h = p->lo_cap + (p->hi_cap - p->hi_lo);
    if (h > p->held_most) p->held_most = h;
}

/* The high piece's place: from the lowest data (a string constant) in
 * the top 24 KB of the address space, or the bridge's start, to the
 * top. Set while nothing is held there. */
static void layout(nb_program* p) {
    size_t top = p->mem_max;
    if (top < NB_TOP_AREA + NB_GRANULE) {
        p->hi_lo = p->hi_used = p->hi_cap = p->hi_end = top;
        note_held(p);
        return;
    }
    size_t lo = top - NB_BRIDGE_AREA;
    for (int i = 0; i < p->n_data; i++) {
        size_t o = p->data_off[i];
        if (o >= top - NB_TOP_AREA && o < lo) lo = o;
    }
    lo = G_DOWN(lo);
    if (lo < p->lo_cap) lo = G_UP(p->lo_cap);
    if (lo >= top) { p->hi_lo = p->hi_used = p->hi_cap = p->hi_end = top; note_held(p); return; }
    p->hi_lo = p->hi_used = p->hi_cap = lo;
    p->hi_end = top;
    note_held(p);
}

static int ensure_memory(nb_program* p) {
    if (p->mem_max) return 0;
    int pages = p->requested_pages > 0 ? p->requested_pages : NB_DEFAULT_MEMORY_PAGES;
    /* Guard against absurd asks at load time. The runtime grow path is
     * how modules legitimately get past this; the initial size is
     * meant for declared steady-state size. */
    if (pages > max_pages_of(p)) pages = max_pages_of(p);
    if (!pool_fits(p, pages)) return -1;
    p->mem_max = (size_t)pages * NB_PAGE_SIZE;
    if (p->pool) p->pool->used += pages;
    layout(p);
    return 0;
}

void nb_program_set_mem_limits(nb_program* p, int max_pages, nb_mem_pool* pool) {
    if (!p) return;
    p->max_pages = max_pages > 0 ? max_pages : 0;
    if (pool && !p->pool) {
        p->pool = pool;
        if (p->mem_max) pool->used += (int)(p->mem_max / NB_PAGE_SIZE);
    }
}

/* Room for add more bytes: the device's own answer first (the watch
 * keeps a reserve for itself), then the allocator's. */
static const nb_program* g_mem_busy;
const nb_program* nb_mem_busy(void) { return g_mem_busy; }
static int g_room_skip;     /* a state read back: what it had, not growth (no reserve asked) */
static int room_for_p(const nb_program* p, size_t add) {
    if (!g_mem_room || g_room_skip) return 1;
    const nb_program* was = g_mem_busy;
    g_mem_busy = p;
    int ok = g_mem_room(add) == 0;
    g_mem_busy = was;
    return ok;
}
#define room_for(add) room_for_p(p, (add))

/* The low piece usable to `end` (end at most its limit). */
static int lo_grow(nb_program* p, size_t end) {
    size_t want = G_UP(end);
    size_t limit = p->hi_end > p->hi_lo ? p->hi_lo : p->mem_max;
    if (want > limit) want = limit;
    if (want <= p->lo_cap) { if (want > p->lo_used) p->lo_used = want; return 0; }
    /* growing again: some room above, so a module growing a little at
     * a time does not move its block each time (given back by
     * nb_program_mem_trim) */
    size_t extra = p->lo_cap ? G_UP(want / 4) : 0;
    if (extra > 256 * 1024) extra = 256 * 1024;
    size_t cap = want + extra > limit ? limit : want + extra;
    if (!room_for(cap - p->lo_cap)) {
        cap = want;
        if (!room_for(cap - p->lo_cap)) { p->mem_short = 1; return -1; }
    }
    uint8_t* nm = realloc(p->memory, cap);
    if (!nm && cap > want) { cap = want; nm = realloc(p->memory, cap); }
    if (!nm) { p->mem_short = 1; return -1; }
    memset(nm + p->lo_cap, 0, cap - p->lo_cap);
    p->memory = nm;
    p->lo_cap = cap;
    p->lo_used = want;
    note_held(p);
    return 0;
}

/* The high piece usable to `end` (hi_lo < end <= hi_end). */
static int hi_grow(nb_program* p, size_t end) {
    size_t want = G_UP(end);
    if (want > p->hi_end) want = p->hi_end;
    if (want <= p->hi_cap) { if (want > p->hi_used) p->hi_used = want; return 0; }
    if (!room_for(want - p->hi_cap)) { p->mem_short = 1; return -1; }
    uint8_t* nm = realloc(p->hi_mem, want - p->hi_lo);
    if (!nm) { p->mem_short = 1; return -1; }
    memset(nm + (p->hi_cap - p->hi_lo), 0, want - p->hi_cap);
    p->hi_mem = nm;
    p->hi_cap = p->hi_used = want;
    note_held(p);
    return 0;
}

/* The two pieces become one low piece (an access between them, across
 * the line, or above the high one): the low one grows over the high
 * one's place and takes its bytes. */
static int join(nb_program* p) {
    if (p->hi_end <= p->hi_lo) return 0;
    size_t hl = p->hi_lo, hu = p->hi_used, hc = p->hi_cap, he = p->hi_end;
    p->hi_lo = p->hi_used = p->hi_cap = p->hi_end = p->mem_max;   /* no high piece */
    if (hc > hl && lo_grow(p, hu) != 0) {
        p->hi_lo = hl; p->hi_used = hu; p->hi_cap = hc; p->hi_end = he;
        note_held(p);
        return -1;
    }
    if (hc > hl) memcpy(p->memory + hl, p->hi_mem, hu - hl);
    free(p->hi_mem);
    p->hi_mem = NULL;
    note_held(p);
    return 0;
}

int nb_mem_join(nb_program* p) { return join(p); }

uint8_t* nb_mem_slow(nb_program* p, uint32_t addr, uint32_t n) {
    size_t a = addr, end = (size_t)addr + n;
    if (a >= p->hi_lo && end <= p->hi_used) return p->hi_mem + (a - p->hi_lo);   /* held, high */
    p->mem_short = 0;
    if (end <= p->lo_used) return p->memory + a;
    if (!p->mem_max && ensure_memory(p) != 0) { p->mem_short = 1; return NULL; }
    if (end > p->mem_max) return NULL;
    if (p->hi_end > p->hi_lo) {
        if (a >= p->hi_lo && end <= p->hi_end) {
            if (end > p->hi_used && hi_grow(p, end) != 0) return NULL;
            return p->hi_mem + (a - p->hi_lo);
        }
        if (end > p->hi_lo && join(p) != 0) return NULL;
    }
    if (lo_grow(p, end) != 0) return NULL;
    return p->memory + a;
}

/* The state, set aside and read back (nb_program_state_save/_load):
 * a header, the globals, the low piece, the high piece. */
#define NB_STATE_MAGIC 0x3153424Eu     /* "NBS1" */
typedef struct { uint32_t magic, n_globals, mem_max, lo_n, hi_lo, hi_n; } nb_state_head;
int nb_program_state_save(nb_program* p, nb_state_io write, void* u) {
    if (!p || !write) return -1;
    nb_state_head h;
    h.magic = NB_STATE_MAGIC;
    h.n_globals = (uint32_t)p->n_globals;
    h.mem_max = (uint32_t)p->mem_max;
    h.lo_n = (uint32_t)p->lo_used;
    h.hi_lo = (uint32_t)p->hi_lo;
    h.hi_n = (uint32_t)(p->hi_end > p->hi_lo ? p->hi_used - p->hi_lo : 0);
    if (write(u, &h, sizeof h) != 0) return -1;
    if (p->n_globals && write(u, p->globals, (size_t)p->n_globals * 4) != 0) return -1;
    if (h.lo_n && write(u, p->memory, h.lo_n) != 0) return -1;
    if (h.hi_n && write(u, p->hi_mem, h.hi_n) != 0) return -1;
    return 0;
}
int nb_program_state_load(nb_program* p, nb_state_io read, void* u) {
    nb_state_head h;
    if (!p || !read || read(u, &h, sizeof h) != 0) return -2;
    if (h.magic != NB_STATE_MAGIC || h.n_globals != (uint32_t)p->n_globals) return -3;
    if (!p->mem_max && ensure_memory(p) != 0) return -4;
    /* pages grown while it ran, grown again: the same address space */
    if (h.mem_max > p->mem_max &&
        nb_program_mem_grow(p, (int)((h.mem_max - p->mem_max) / NB_PAGE_SIZE)) < 0) return -5;
    if (h.mem_max != p->mem_max) return -6;
    int32_t* g = h.n_globals ? malloc((size_t)h.n_globals * 4) : NULL;
    if (h.n_globals && (!g || read(u, g, (size_t)h.n_globals * 4) != 0)) { free(g); return -7; }
    /* the pieces as they were: one (joined) or two at the same line */
    int had_hi = h.hi_n > 0 || h.hi_lo < h.mem_max;
    if (!had_hi && p->hi_end > p->hi_lo && join(p) != 0) { free(g); return -8; }
    if (had_hi && (p->hi_end <= p->hi_lo || h.hi_lo != p->hi_lo)) { free(g); return -9; }
    g_room_skip = 1;
    int lo_ok = !h.lo_n || lo_grow(p, h.lo_n) == 0;
    int hi_ok = !h.hi_n || hi_grow(p, h.hi_lo + h.hi_n) == 0;
    g_room_skip = 0;
    if (!lo_ok || !hi_ok) { free(g); return -12; }        /* no memory: the caller keeps the state */
    if (h.lo_n && read(u, p->memory, h.lo_n) != 0) { free(g); return -10; }
    if (h.hi_n && read(u, p->hi_mem, h.hi_n) != 0) { free(g); return -11; }
    if (h.n_globals) memcpy(p->globals, g, (size_t)h.n_globals * 4);
    free(g);
    return 0;
}

/* Highest byte not 0 below `used` in a piece, plus one (0: none). */
static size_t last_used(const uint8_t* m, size_t used) {
    size_t g = G_UP(used);
    while (g > 0) {
        size_t from = g - NB_GRANULE, to = from + NB_GRANULE > used ? used : from + NB_GRANULE;
        for (size_t i = to; i > from; i--) if (m[i - 1]) return i;
        g = from;
    }
    return 0;
}

/* Grow linear memory by `add_pages` 64KB pages of address space. Nothing
 * is allocated: the new pages are held when first touched. Returns the
 * previous page count on success or -1 on failure (pages would exceed
 * the cap or the pool). */
int nb_program_mem_grow(nb_program* p, int add_pages) {
    if (!p) return -1;
    if (add_pages <= 0) return -1;
    if (ensure_memory(p) != 0) return -1;
    size_t cur_pages = p->mem_max / NB_PAGE_SIZE;
    size_t new_pages = cur_pages + (size_t)add_pages;
    /* Per-module cap (NB_MAX_PAGES, or less for a module outside the
     * system), and the shared pool of such modules. */
    if (new_pages > (size_t)max_pages_of(p)) return -1;
    if (!pool_fits(p, add_pages)) return -1;
    p->mem_max = new_pages * NB_PAGE_SIZE;
    if (p->pool) p->pool->used += add_pages;
    return (int)cur_pages;
}

/* Setter so the parser/loader can declare initial size before ensure_memory. */
void nb_program_set_initial_pages(nb_program* p, int pages) {
    if (!p) return;
    if (pages < 0) pages = 0;
    if (pages > max_pages_of(p)) pages = max_pages_of(p);
    p->requested_pages = pages;
    /* The address space was made at link time with the default size;
     * a larger declared size moves its top (strings, bridge) up. */
    size_t want = (size_t)pages * NB_PAGE_SIZE;
    if (p->mem_max && want > p->mem_max) {
        int add = (int)((want - p->mem_max) / NB_PAGE_SIZE);
        if (!pool_fits(p, add)) return;
        /* what the old top held (at link: only the data) */
        if (p->hi_cap > p->hi_lo && last_used(p->hi_mem, p->hi_used - p->hi_lo)) {
            if (join(p) != 0) return;
        } else {
            free(p->hi_mem);
            p->hi_mem = NULL;
            p->hi_lo = p->hi_used = p->hi_cap = p->hi_end = p->mem_max;
        }
        p->mem_max = want;
        if (p->pool) p->pool->used += add;
        layout(p);
    }
    apply_data(p);
}

static void apply_data(struct nb_program* p) {
    if (!p->mem_max) return;
    for (int i = 0; i < p->n_data; i++) {
        if ((size_t)p->data_off[i] + (size_t)p->data_len[i] <= p->mem_max)
            nb_program_mem_write(p, p->data_off[i], p->data_bytes[i], (size_t)p->data_len[i]);
    }
}

/* One past the last byte of the data (the string constants), 0 if none. */
size_t nb_program_data_end(const nb_program* p) {
    size_t e = 0;
    for (int i = 0; p && i < p->n_data; i++)
        if ((size_t)p->data_off[i] + (size_t)p->data_len[i] > e) e = (size_t)p->data_off[i] + (size_t)p->data_len[i];
    return e;
}

/* Bytes held now (both pieces), and the most ever held. */
size_t nb_program_mem_held(const nb_program* p) {
    return p ? p->lo_cap + (p->hi_cap - p->hi_lo) : 0;
}
size_t nb_program_mem_held_most(const nb_program* p) {
    return p ? p->held_most : 0;
}

/* Give back what is held but not used: the room kept above each piece,
 * and the granules at its end that are all zero (unheld memory reads as
 * zero, so nothing the module sees changes). Called only between calls
 * into the module (the shell: a window closed, a module loaded). The
 * bytes given back. */
size_t nb_program_mem_trim(nb_program* p) {
    if (!p) return 0;
    size_t before = nb_program_mem_held(p);
    size_t lo = p->memory ? G_UP(last_used(p->memory, p->lo_used)) : 0;
    if (lo < p->lo_cap) {
        if (lo == 0) { free(p->memory); p->memory = NULL; }
        else { uint8_t* nm = realloc(p->memory, lo); if (nm) p->memory = nm; else lo = p->lo_cap; }
        p->lo_cap = lo;
        if (p->lo_used > lo) p->lo_used = lo;
    }
    if (p->hi_cap > p->hi_lo) {
        size_t hu = p->hi_lo + G_UP(last_used(p->hi_mem, p->hi_used - p->hi_lo));
        if (hu < p->hi_cap) {
            if (hu == p->hi_lo) { free(p->hi_mem); p->hi_mem = NULL; }
            else { uint8_t* nm = realloc(p->hi_mem, hu - p->hi_lo); if (nm) p->hi_mem = nm; else hu = p->hi_cap; }
            p->hi_cap = hu;
            if (p->hi_used > hu) p->hi_used = hu;
        }
    }
    note_held(p);
    size_t after = nb_program_mem_held(p);
    return before > after ? before - after : 0;
}

/* dst's memory made the same as src's (tests: the native side made the
 * interpreter's after a budget trap). */
int nb_program_mem_copy(nb_program* dst, const nb_program* src) {
    if (!dst || !src) return -1;
    size_t hn = src->hi_cap - src->hi_lo;
    uint8_t* lo = src->lo_cap ? malloc(src->lo_cap) : NULL;
    uint8_t* hi = hn ? malloc(hn) : NULL;
    if ((src->lo_cap && !lo) || (hn && !hi)) { free(lo); free(hi); return -1; }
    if (lo) memcpy(lo, src->memory, src->lo_cap);
    if (hi) memcpy(hi, src->hi_mem, hn);
    free(dst->memory); free(dst->hi_mem);
    dst->memory = lo; dst->hi_mem = hi;
    dst->lo_used = src->lo_used; dst->lo_cap = src->lo_cap;
    dst->hi_lo = src->hi_lo; dst->hi_used = src->hi_used;
    dst->hi_cap = src->hi_cap; dst->hi_end = src->hi_end;
    dst->mem_max = src->mem_max;
    note_held(dst);
    return 0;
}

/* Set the memory base offset added to all load/store addresses.
 * Default is 0 (absolute addressing). The kernel uses non-zero values
 * to give each desktop slot its own per-instance memory region. */
void nb_program_set_mem_base(nb_program* p, uint32_t base) {
    if (!p) return;
    p->mem_base = base;
}

uint32_t nb_program_get_mem_base(const nb_program* p) {
    return p ? p->mem_base : 0;
}

int nb_prog_nfuncs(const nb_program* p) { return p ? (int)vlen(p->funcs) : 0; }
int nb_prog_nhosts(const nb_program* p) { return p ? (int)vlen(p->hosts) : 0; }

/* Find a local function by name. Returns index or -1. */
static int find_func(const nb_program* p, const char* name) {
    int n = (int)vlen(p->funcs);
    for (int i = 0; i < n; i++)
        if (!strcmp(p->funcs[i].name, name)) return i;
    return -1;
}
static int find_host(const phost* hosts, int n, const char* name) {
    for (int i = 0; i < n; i++)
        if (!strcmp(hosts[i].name, name)) return i;
    return -1;
}

/* Read a 4-byte little-endian int from bytecode. */
static int32_t read_le32(const unsigned char* p) {
    return (int32_t)((uint32_t)p[0] |
                     ((uint32_t)p[1] << 8) |
                     ((uint32_t)p[2] << 16) |
                     ((uint32_t)p[3] << 24));
}
static void write_le32(unsigned char* p, uint32_t v) {
    p[0] = v & 0xFF; p[1] = (v >> 8) & 0xFF;
    p[2] = (v >> 16) & 0xFF; p[3] = (v >> 24) & 0xFF;
}

nb_program* nb_program_link(const nb_bytecode* bc,
                            const nb_host_binding* hb, int nhb) {
    if (!bc) return NULL;
    nb_program* p = calloc(1, sizeof(nb_program));
    if (!p) return NULL;
    p->funcs = vec_new(sizeof(pfunc));
    p->hosts = vec_new(sizeof(phost));
    if (!p->funcs || !p->hosts) { nb_program_free(p); return NULL; }

    /* Copy host bindings */
    for (int i = 0; i < nhb; i++) {
        phost h;
        h.name = strdup(hb[i].name);
        h.n_params = hb[i].n_params;
        h.returns = hb[i].returns;
        h.fn = hb[i].fn;
        h.user = hb[i].user;
        if (!h.name) { nb_program_free(p); return NULL; }
        void* nv = vpush(p->hosts, &h);
        if (!nv) { free(h.name); nb_program_free(p); return NULL; }
        p->hosts = nv;
    }

    p->n_data = nb_bytecode_data_count(bc);
    if (p->n_data > 0) {
        p->data_off   = calloc((size_t)p->n_data, sizeof(uint32_t));
        p->data_bytes = calloc((size_t)p->n_data, sizeof(unsigned char*));
        p->data_len   = calloc((size_t)p->n_data, sizeof(int));
        if (!p->data_off || !p->data_bytes || !p->data_len) {
            nb_program_free(p); return NULL;
        }
        for (int i = 0; i < p->n_data; i++) {
            const unsigned char* b; uint32_t off; int len;
            nb_bytecode_data(bc, i, &off, &b, &len);
            p->data_off[i] = off; p->data_len[i] = len;
            p->data_bytes[i] = malloc((size_t)len);
            if (!p->data_bytes[i]) { nb_program_free(p); return NULL; }
            memcpy(p->data_bytes[i], b, (size_t)len);
        }
    }
    /* The address space (nothing held yet: the high piece's place comes
     * from where the data lie), then the data. */
    if (ensure_memory(p) != 0) { nb_program_free(p); return NULL; }
    apply_data(p);

    p->n_globals = nb_bytecode_global_count(bc);
    if (p->n_globals > 0) {
        p->globals = calloc((size_t)p->n_globals, sizeof(int32_t));
        if (!p->globals) { nb_program_free(p); return NULL; }
        for (int i = 0; i < p->n_globals; i++)
            p->globals[i] = nb_bytecode_global_init(bc, i);
    }

    /* Copy each function's bytecode and metadata */
    int nf = nb_bytecode_func_count(bc);
    for (int i = 0; i < nf; i++) {
        const nb_emitted_func* f = nb_bytecode_func(bc, i);
        pfunc pf;
        memset(&pf, 0, sizeof(pf));
        pf.name = strdup(f->name);
        pf.param_count = f->param_count;
        pf.local_count = f->local_count;
        pf.returns = f->returns;
        pf.bytecode = malloc(f->bytecode_len);
        if (!pf.name || (f->bytecode_len > 0 && !pf.bytecode)) {
            free(pf.name); free(pf.bytecode);
            nb_program_free(p); return NULL;
        }
        if (f->bytecode_len) memcpy(pf.bytecode, f->bytecode, f->bytecode_len);   /* empty body: no source */
        pf.bytecode_len = f->bytecode_len;
        int nl = f->param_count + f->local_count;
        if (nl > 0 && (pf.lfloat = calloc((size_t)nl, 1)) != NULL) {
            for (int k = 0; k < f->param_count; k++)
                pf.lfloat[k] = f->param_types && f->param_types[k] == NB_T_F32;
            for (int k = 0; k < f->local_count; k++)
                pf.lfloat[f->param_count + k] =
                    f->local_types && f->local_types[k] == NB_T_F32;
        }
        void* nv = vpush(p->funcs, &pf);
        if (!nv) { free(pf.name); free(pf.bytecode); free(pf.lfloat);
                   nb_program_free(p); return NULL; }
        p->funcs = nv;
    }

    /* Resolve call sites. For each function, walk its callSites. */
    int n_hosts = (int)vlen(p->hosts);
    for (int i = 0; i < nf; i++) {
        const nb_emitted_func* f = nb_bytecode_func(bc, i);
        pfunc* pf = &p->funcs[i];
        for (int j = 0; j < f->n_call_sites; j++) {
            const char* target = f->call_targets[j];
            int off = f->call_offsets[j];
            int local = find_func(p, target);
            if (local >= 0) {
                /* Local function index, low bit cleared */
                write_le32(pf->bytecode + off, (uint32_t)local);
            } else {
                int host = find_host(p->hosts, n_hosts, target);
                if (host < 0) {
                    /* Unresolved — bail out */
                    nb_program_free(p);
                    return NULL;
                }
                write_le32(pf->bytecode + off,
                           NB_HOST_BIT | (uint32_t)host);
            }
        }
    }
#if NB_HAVE_NATIVE && defined(NB_NATIVE_AT_LINK)
    /* Test builds: every program runs as native code. */
    nb_program_compile_native(p, NULL);
#endif
    return p;
}

void nb_program_free(nb_program* p) {
    if (!p) return;
#if NB_HAVE_NATIVE
    nb_native_free(p);
#endif
    int nf = (int)vlen(p->funcs);
    for (int i = 0; i < nf; i++) {
        free(p->funcs[i].name);
        free(p->funcs[i].bytecode);
        free(p->funcs[i].jt_end);
        free(p->funcs[i].jt_else);
        free(p->funcs[i].lfloat);
    }
    vfree(p->funcs);
    int nh = (int)vlen(p->hosts);
    for (int i = 0; i < nh; i++) free(p->hosts[i].name);
    vfree(p->hosts);
    if (p->pool && p->mem_max) p->pool->used -= (int)(p->mem_max / NB_PAGE_SIZE);
    free(p->memory);
    free(p->hi_mem);
    free(p->globals);
    if (p->data_bytes)
        for (int i = 0; i < p->n_data; i++) free(p->data_bytes[i]);
    free(p->data_bytes); free(p->data_off); free(p->data_len);
    free(p);
}

/* Reads see unheld memory as zero; nothing is grown by a read from
 * outside (a host service, the bridge). */
int nb_program_mem_read(nb_program* p, uint32_t addr,
                        uint8_t* buf, size_t max_len, size_t* out_len) {
    if (!p || !buf || !p->mem_max) return -1;
    if (addr >= p->mem_max) {
        if (out_len) *out_len = 0;
        return -1;
    }
    size_t a = addr, avail = p->mem_max - a;
    size_t take = max_len < avail ? max_len : avail, done = 0;
    while (done < take) {
        size_t k, at = a + done, left = take - done;
        if (at < p->lo_used) {
            k = p->lo_used - at < left ? p->lo_used - at : left;
            memcpy(buf + done, p->memory + at, k);
        } else if (p->hi_end > p->hi_lo && at >= p->hi_lo && at < p->hi_used) {
            k = p->hi_used - at < left ? p->hi_used - at : left;
            memcpy(buf + done, p->hi_mem + (at - p->hi_lo), k);
        } else {
            /* unheld: zero up to the next held byte */
            size_t next = p->mem_max;
            if (p->hi_end > p->hi_lo && at < p->hi_lo) next = p->hi_lo;
            k = next - at < left ? next - at : left;
            memset(buf + done, 0, k);
        }
        done += k;
    }
    if (out_len) *out_len = take;
    return 0;
}

static int all_zero(const uint8_t* b, size_t n) {
    for (size_t i = 0; i < n; i++) if (b[i]) return 0;
    return 1;
}

/* Writes grow what is held, a piece at a time (zeros into unheld memory
 * hold nothing: it reads as zero already). */
int nb_program_mem_write(nb_program* p, uint32_t addr,
                         const uint8_t* buf, size_t len) {
    if (!p || !buf) return -1;
    if (!p->mem_max && ensure_memory(p) != 0) return -1;
    /* Written so it cannot wrap: a huge len (a negative length from a
     * host service, cast to size_t) made (size_t)addr + len overflow and
     * pass, and memcpy ran far past the module's memory. */
    if (addr > p->mem_max || len > p->mem_max - addr) return -1;
    size_t done = 0;
    while (done < len) {
        size_t at = (size_t)addr + done, left = len - done, k = left;
        int held;
        if (at < p->lo_used) { k = p->lo_used - at; held = 1; }
        else if (p->hi_end > p->hi_lo && at >= p->hi_lo && at < p->hi_end) {
            k = p->hi_end - at; held = at < p->hi_used;
            if (held && p->hi_used - at < k) k = p->hi_used - at;
        } else {
            held = 0;
            if (p->hi_end > p->hi_lo && at < p->hi_lo) k = p->hi_lo - at;
            if (k > NB_GRANULE * 16) k = NB_GRANULE * 16;
        }
        if (k > left) k = left;
        if (!held && all_zero(buf + done, k)) { done += k; continue; }
        uint8_t* m = nb_mem_slow(p, (uint32_t)at, (uint32_t)k);
        if (!m) return -1;
        memcpy(m, buf + done, k);
        done += k;
    }
    return 0;
}

/* The address space in bytes (pages x 64 KB; what is held:
 * nb_program_mem_held). */
size_t nb_program_mem_size(const nb_program* p) {
    return p ? p->mem_max : 0;
}

/* An access's host pointer: the low piece (the fast path), else the
 * slow path (the high piece where held: the strings, the bridge; grow,
 * join, or NULL: trap). Kept out of line: the interpreter's loop stays
 * as small as it was (inline, the high piece check made it ~10% slower). */
#define MEM_AT(p, a, n) \
    (__builtin_expect((size_t)(a) + (n) <= (p)->lo_used, 1) ? (p)->memory + (a) \
     : nb_mem_slow((p), (a), (n)))

/* An access the slow path refused: past the address space, or no
 * memory to hold it. */
static void mem_trap(const nb_program* p, char* m, size_t n, const char* fn,
                     const char* op, uint32_t addr) {
    if (p->mem_short)
        snprintf(m, n, "%s: %s at 0x%x: out of memory", fn, op, addr);
    else
        snprintf(m, n, "%s: %s OOB at 0x%x", fn, op, addr);
}

/* ─── Interpreter ────────────────────────────────────────────────────── */

/* Block frame: tracks where to jump for branch/jump/end. */
typedef struct {
    int   kind;       /* 0=block, 1=loop, 2=if, 3=else */
    int   start_pc;   /* opcode position right after the opener */
    int   end_pc;     /* matched 'end' position (precomputed) */
    int   else_pc;    /* for if: position of 'else' or end_pc if none */
    int   stack_in;   /* value-stack depth on entry (for restore) */
} bframe;

/* Pre-scan a function body to compute matching end / else positions
 * for every block opener. Returns 0 on success, -1 on imbalance. The
 * caller frees the returned arrays. */
typedef struct {
    int* end_pos;   /* parallel to bytecode positions; -1 if not opener */
    int* else_pos;
} jump_table;
static int build_jump_table(const unsigned char* bc, size_t n,
                            jump_table* out);

int nb_build_jump_table(const unsigned char* bc, size_t n,
                        int** end_pos, int** else_pos) {
    jump_table jt;
    if (build_jump_table(bc, n, &jt) != 0) return -1;
    *end_pos = jt.end_pos; *else_pos = jt.else_pos;
    return 0;
}

static int build_jump_table(const unsigned char* bc, size_t n,
                            jump_table* out) {
    out->end_pos = malloc(sizeof(int) * n);
    out->else_pos = malloc(sizeof(int) * n);
    if (!out->end_pos || !out->else_pos) {
        free(out->end_pos); free(out->else_pos);
        out->end_pos = NULL; out->else_pos = NULL;
        return -1;
    }
    for (size_t i = 0; i < n; i++) {
        out->end_pos[i] = -1;
        out->else_pos[i] = -1;
    }

    /* Stack of opener positions */
    int* stack = malloc(sizeof(int) * (n + 1));
    if (!stack) { free(out->end_pos); free(out->else_pos); return -1; }
    int sp = 0;

    size_t i = 0;
    while (i < n) {
        unsigned char op = bc[i];
        size_t isz = 1;
        switch (op) {
            case 1: case 2: case 3: case 4: case 5:
            case 8: case 9: case 46:
            case 55: case 56: case 57:
                isz = 5; break;
            default: isz = 1; break;
        }
        if (op == 50 || op == 53 || op == 54) { /* if, block, loop */
            stack[sp++] = (int)i;
        } else if (op == 51) { /* else */
            if (sp == 0) { free(stack); return -1; }
            int opener = stack[sp - 1];
            if (bc[opener] != 50) { /* else only matches if */
                free(stack); return -1;
            }
            out->else_pos[opener] = (int)i;
        } else if (op == 52) { /* end */
            if (sp == 0) {
                /* Trailing function-end: ignore */
                if (i + 1 == n) { i += isz; continue; }
                free(stack); return -1;
            }
            int opener = stack[--sp];
            out->end_pos[opener] = (int)i;
            if (bc[opener] == 50 && out->else_pos[opener] < 0) {
                /* if with no else: else_pos = end_pos */
                out->else_pos[opener] = (int)i;
            }
        }
        i += isz;
    }
    free(stack);
    if (sp != 0) {
        free(out->end_pos); free(out->else_pos);
        return -1;
    }
    return 0;
}


/* 1 when the C stack is nearly used up. The kernel provides the real
 * one on the Pi (kernel/kernel.c: compares sp with the core's stack
 * floor); elsewhere (host tests) there is nothing to check. */
__attribute__((weak)) int nb_stack_low(void) { return 0; }

/* Execute one function. Returns 0 on success (return value left in
 * *out_ret if the function returns), or non-zero on trap. */
int nb_interp_run_func(nb_exec* X, int fn_idx,
                       int32_t* out_ret, int* out_returns) {
    nb_program* prog = X->prog;
#if NB_HAVE_NATIVE
    /* Compiled: run the native code (it counts the depth itself). */
    if (prog->funcs[fn_idx].ncode) {
        int nr = nb_native_run(X, fn_idx, out_ret, out_returns);
        if (nr >= 0) return nr;
    }
#endif
    int32_t* stack = X->stack;
    int* sp = &X->sp;
    int sp_cap = X->sp_cap;
    int insn_max = X->insn_max;
    char* trap_msg = X->trap_msg;
    size_t trap_msg_sz = X->trap_msg_sz;
    if (++X->depth > X->depth_max) {
        snprintf(trap_msg, trap_msg_sz, "call depth exceeded %d", X->depth_max);
        return 1;
    }
    if (nb_stack_low()) {
        snprintf(trap_msg, trap_msg_sz, "stack nearly full at call depth %d", X->depth);
        return 1;
    }
    pfunc* f = &prog->funcs[fn_idx];

    /* Locals frame (params + locals) */
    int n_locals = f->param_count + f->local_count;
    int32_t* locals = NULL;
    if (n_locals > 0) {
        locals = calloc(n_locals, sizeof(int32_t));
        if (!locals) { snprintf(trap_msg, trap_msg_sz, "OOM"); return 1; }
        /* Pop params from stack into locals[0..param_count-1] */
        if (*sp < f->param_count) {
            free(locals);
            snprintf(trap_msg, trap_msg_sz, "%s: not enough args on stack",
                     f->name);
            return 1;
        }
        for (int i = f->param_count - 1; i >= 0; i--)
            locals[i] = stack[--(*sp)];
    }

    /* The function's jump table is built on its first call and kept:
     * building it means scanning the whole body, which used to happen on
     * every call. */
    if (!f->jt_end) {
        jump_table built;
        if (build_jump_table(f->bytecode, f->bytecode_len, &built) != 0) {
            free(locals);
            snprintf(trap_msg, trap_msg_sz, "%s: malformed control flow", f->name);
            return 1;
        }
        f->jt_end = built.end_pos;
        f->jt_else = built.else_pos;
    }
    jump_table jt = { f->jt_end, f->jt_else };

    /* Block stack — 32 nested block/loop/if is plenty per function.
     * Was 256, shrunk to 32 so bare-metal recursion has room (each call
     * frame eats ~5KB → ran out of 16KB stack at fact(9) before this). */
    bframe bs[NB_MAX_NEST];
    int bsp = 0;

    int sp_base = *sp;  /* operand stack base for this frame */
    uint32_t memoff = 0; /* offset prefix for the next memory op */
    int trap = 0;
    int rc = 0;
    size_t pc = 0;

    while (pc < f->bytecode_len) {
        if (++X->icount > insn_max && insn_max > 0) {
            snprintf(trap_msg, trap_msg_sz, "instruction limit %d exceeded",
                     insn_max);
            /* not `break`: that went on to done_ok, which for a function
             * with a result could replace this message */
            trap = 1; goto done;
        }

        unsigned char op = f->bytecode[pc];
        int32_t arg = 0;
        size_t isz = 1;
        if (op == 1 || op == 2 || op == 3 || op == 4 || op == 5 ||
            op == 8 || op == 9 || op == 46 ||
            op == 55 || op == 56 || op == 57) {
            if (pc + 5 > f->bytecode_len) {
                snprintf(trap_msg, trap_msg_sz,
                         "%s: truncated arg at pc=%zu", f->name, pc);
                trap = 1; break;
            }
            arg = read_le32(f->bytecode + pc + 1);
            isz = 5;
        }

        #define POP() (stack[--(*sp)])
        #define PUSH(v) do { \
            if (*sp >= sp_cap) { \
                snprintf(trap_msg, trap_msg_sz, \
                         "%s: stack overflow", f->name); \
                trap = 1; goto done; \
            } \
            stack[(*sp)++] = (v); \
        } while (0)
        #define NEED(n) do { \
            if (*sp - sp_base < (n)) { \
                snprintf(trap_msg, trap_msg_sz, \
                         "%s: stack underflow at pc=%zu", f->name, pc); \
                trap = 1; goto done; \
            } \
        } while (0)

        switch (op) {
            case 0: /* nop */ break;
            case 1: /* push imm */ PUSH(arg); break;
            case 2: /* pushf — IEEE-754 bits in arg */ PUSH(arg); break;
            case 3: /* get */
                if (arg < 0 || arg >= n_locals) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: get %d out of range", f->name, arg);
                    trap = 1; goto done;
                }
                PUSH(locals[arg]);
                break;
            case 4: /* set */
                NEED(1);
                if (arg < 0 || arg >= n_locals) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: set %d out of range", f->name, arg);
                    trap = 1; goto done;
                }
                locals[arg] = POP();
                break;
            case 5: /* tee */
                NEED(1);
                if (arg < 0 || arg >= n_locals) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: tee %d out of range", f->name, arg);
                    trap = 1; goto done;
                }
                locals[arg] = stack[*sp - 1];
                break;
            case 6: /* drop */ NEED(1); (*sp)--; break;
            case 7: /* dup */
                NEED(1);
                { int32_t top = stack[*sp - 1]; PUSH(top); }
                break;

            /* i32 arithmetic */
            case 10: NEED(2); { int32_t b=POP(),a=POP(); PUSH((int32_t)((uint32_t)a+(uint32_t)b)); } break;   /* wraps, as NB says (no C overflow) */
            case 11: NEED(2); { int32_t b=POP(),a=POP(); PUSH((int32_t)((uint32_t)a-(uint32_t)b)); } break;
            case 12: NEED(2); { int32_t b=POP(),a=POP(); PUSH((int32_t)((uint32_t)a*(uint32_t)b)); } break;
            case 13: NEED(2); { int32_t b=POP(),a=POP();
                if (b == 0) { snprintf(trap_msg, trap_msg_sz,
                              "%s: div by zero", f->name);
                              trap = 1; goto done; }
                if (a == INT32_MIN && b == -1) {
                              snprintf(trap_msg, trap_msg_sz,
                              "%s: integer overflow", f->name);
                              trap = 1; goto done; }
                PUSH(a/b); } break;
            case 14: NEED(2); { int32_t b=POP(),a=POP();
                if (b == 0) { snprintf(trap_msg, trap_msg_sz,
                              "%s: mod by zero", f->name);
                              trap = 1; goto done; }
                PUSH(b == -1 ? 0 : a%b); } break;
            case 15: NEED(2); { uint32_t b=(uint32_t)POP(),a=(uint32_t)POP();
                if (b == 0) { snprintf(trap_msg, trap_msg_sz,
                              "%s: div by zero", f->name);
                              trap = 1; goto done; }
                PUSH((int32_t)(a/b)); } break;
            case 16: NEED(2); { uint32_t b=(uint32_t)POP(),a=(uint32_t)POP();
                if (b == 0) { snprintf(trap_msg, trap_msg_sz,
                              "%s: mod by zero", f->name);
                              trap = 1; goto done; }
                PUSH((int32_t)(a%b)); } break;

            /* comparisons (signed) */
            case 20: NEED(2); { int32_t b=POP(),a=POP(); PUSH(a==b); } break;
            case 21: NEED(2); { int32_t b=POP(),a=POP(); PUSH(a!=b); } break;
            case 22: NEED(2); { int32_t b=POP(),a=POP(); PUSH(a<b);  } break;
            case 23: NEED(2); { int32_t b=POP(),a=POP(); PUSH(a>b);  } break;
            case 24: NEED(2); { int32_t b=POP(),a=POP(); PUSH(a<=b); } break;
            case 25: NEED(2); { int32_t b=POP(),a=POP(); PUSH(a>=b); } break;
            case 26: NEED(1); { int32_t a=POP(); PUSH(a==0); } break;
            /* comparisons (unsigned) */
            case 27: NEED(2); { uint32_t b=(uint32_t)POP(),a=(uint32_t)POP(); PUSH(a<b);  } break;
            case 28: NEED(2); { uint32_t b=(uint32_t)POP(),a=(uint32_t)POP(); PUSH(a>b);  } break;
            case 29: NEED(2); { uint32_t b=(uint32_t)POP(),a=(uint32_t)POP(); PUSH(a<=b); } break;
            case 36: NEED(2); { uint32_t b=(uint32_t)POP(),a=(uint32_t)POP(); PUSH(a>=b); } break;

            case 30: NEED(2); { int32_t b=POP(),a=POP(); PUSH(a&b);  } break;
            case 31: NEED(2); { int32_t b=POP(),a=POP(); PUSH(a|b);  } break;
            case 32: NEED(2); { int32_t b=POP(),a=POP(); PUSH(a^b);  } break;
            case 33: NEED(2); { int32_t b=POP(),a=POP(); PUSH((int32_t)((uint32_t)a<<(b&31))); } break;
            case 34: NEED(2); { int32_t b=POP(),a=POP(); PUSH(a>>(b&31)); } break;
            case 35: NEED(2); { int32_t b=POP(),a=POP(); PUSH((int32_t)((uint32_t)a>>(b&31))); } break;

            case 8: /* global_get */
                if (arg < 0 || arg >= prog->n_globals) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: global_get %d out of range", f->name, arg);
                    trap = 1; goto done;
                }
                PUSH(prog->globals[arg]);
                break;
            case 9: /* global_set */
                NEED(1);
                if (arg < 0 || arg >= prog->n_globals) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: global_set %d out of range", f->name, arg);
                    trap = 1; goto done;
                }
                prog->globals[arg] = POP();
                break;
            case 79: /* mem_size: current size in 64 KB pages */
                PUSH((int32_t)(prog->mem_max / NB_PAGE_SIZE));
                break;
            case 80: { /* mem_grow: add n pages; old size, or -1 if refused */
                NEED(1);
                int32_t add = POP();
                if (add == 0) { PUSH((int32_t)(prog->mem_max / NB_PAGE_SIZE)); break; }
                PUSH(add < 0 ? -1 : nb_program_mem_grow(prog, add));
                break;
            }
            case 46: /* memory offset prefix */
                memoff = (uint32_t)arg;
                break;
            case 59: { /* select: c ? a : b */
                NEED(3);
                int32_t c = POP(), b = POP(), a = POP();
                PUSH(c ? a : b);
                break;
            }
            case 44: { /* load16 (unsigned) */
                NEED(1);
                uint32_t addr = (uint32_t)POP() + memoff + prog->mem_base;
                memoff = 0;
                uint8_t* mp = MEM_AT(prog, addr, 2);
                if (!mp) {
                    mem_trap(prog, trap_msg, trap_msg_sz, f->name, "load16", addr);
                    trap = 1; goto done;
                }
                uint16_t v16;
                memcpy(&v16, mp, 2);
                PUSH((int32_t)v16);
                break;
            }
            case 45: { /* store16 */
                NEED(2);
                int32_t val = POP();
                uint32_t addr = (uint32_t)POP() + memoff + prog->mem_base;
                memoff = 0;
                uint8_t* mp = MEM_AT(prog, addr, 2);
                if (!mp) {
                    mem_trap(prog, trap_msg, trap_msg_sz, f->name, "store16", addr);
                    trap = 1; goto done;
                }
                uint16_t v16 = (uint16_t)val;
                memcpy(mp, &v16, 2);
                break;
            }

            /* Memory ops — backed by p->memory. Address is on stack
             * for loads (replaced by value); for stores, address is
             * pushed first then value, both consumed. */
            case 40: { /* load i32 */
                NEED(1);
                uint32_t addr = (uint32_t)POP() + memoff + prog->mem_base;
                memoff = 0;
                uint8_t* mp = MEM_AT(prog, addr, 4);
                if (!mp) {
                    mem_trap(prog, trap_msg, trap_msg_sz, f->name, "load", addr);
                    trap = 1; goto done;
                }
                int32_t v;
                memcpy(&v, mp, 4);
                PUSH(v);
                break;
            }
            case 41: { /* store i32 */
                NEED(2);
                int32_t val = POP();
                uint32_t addr = (uint32_t)POP() + memoff + prog->mem_base;
                memoff = 0;
                uint8_t* mp = MEM_AT(prog, addr, 4);
                if (!mp) {
                    mem_trap(prog, trap_msg, trap_msg_sz, f->name, "store", addr);
                    trap = 1; goto done;
                }
                memcpy(mp, &val, 4);
                break;
            }
            case 42: { /* load8 — sign-extend? live host treats as unsigned. */
                NEED(1);
                uint32_t addr = (uint32_t)POP() + memoff + prog->mem_base;
                memoff = 0;
                uint8_t* mp = MEM_AT(prog, addr, 1);
                if (!mp) {
                    mem_trap(prog, trap_msg, trap_msg_sz, f->name, "load8", addr);
                    trap = 1; goto done;
                }
                PUSH((int32_t)mp[0]);
                break;
            }
            case 43: { /* store8 */
                NEED(2);
                int32_t val = POP();
                uint32_t addr = (uint32_t)POP() + memoff + prog->mem_base;
                memoff = 0;
                uint8_t* mp = MEM_AT(prog, addr, 1);
                if (!mp) {
                    mem_trap(prog, trap_msg, trap_msg_sz, f->name, "store8", addr);
                    trap = 1; goto done;
                }
                mp[0] = (uint8_t)(val & 0xFF);
                break;
            }
            case 67: { /* fload — load f32 (same wire format as i32) */
                NEED(1);
                uint32_t addr = (uint32_t)POP() + memoff + prog->mem_base;
                memoff = 0;
                uint8_t* mp = MEM_AT(prog, addr, 4);
                if (!mp) {
                    mem_trap(prog, trap_msg, trap_msg_sz, f->name, "fload", addr);
                    trap = 1; goto done;
                }
                int32_t bits;
                memcpy(&bits, mp, 4);
                PUSH(bits);
                break;
            }
            case 68: { /* fstore */
                NEED(2);
                int32_t bits = POP();
                uint32_t addr = (uint32_t)POP() + memoff + prog->mem_base;
                memoff = 0;
                uint8_t* mp = MEM_AT(prog, addr, 4);
                if (!mp) {
                    mem_trap(prog, trap_msg, trap_msg_sz, f->name, "fstore", addr);
                    trap = 1; goto done;
                }
                memcpy(mp, &bits, 4);
                break;
            }

            /* if (50) */
            case 50: {
                NEED(1);
                int32_t cond = POP();
                int else_target = jt.else_pos[pc];
                int end_target  = jt.end_pos[pc];
                if (bsp >= NB_MAX_NEST) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: nested deeper than %d", f->name, NB_MAX_NEST);
                    trap = 1; goto done;
                }
                bs[bsp].kind = 2; /* if */
                bs[bsp].start_pc = (int)pc;
                bs[bsp].end_pc = end_target;
                bs[bsp].else_pc = else_target;
                bs[bsp].stack_in = *sp;
                bsp++;
                if (!cond) {
                    /* Jump past `else` (or to end if no else). In the
                     * no-else case, else_pc == end_pc, so jumping past
                     * else_pc also skips the `end` that would otherwise
                     * pop our frame — pop it here. */
                    if (else_target == end_target) {
                        bsp--;
                    }
                    pc = (size_t)else_target + 1;
                    continue;
                }
                /* otherwise fall through into body */
                break;
            }
            case 51: /* else */
                /* End of `then` branch — jump past the matching end,
                 * popping this frame since we won't execute the `end`. */
                if (bsp == 0) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: stray else", f->name);
                    trap = 1; goto done;
                }
                pc = (size_t)bs[bsp-1].end_pc + 1;
                bsp--;
                continue;
            case 52: /* end */
                if (bsp == 0) {
                    /* Trailing function-end: stop */
                    goto done_ok;
                }
                bsp--;
                break;
            case 53: /* block */
                if (bsp >= NB_MAX_NEST) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: nested deeper than %d", f->name, NB_MAX_NEST);
                    trap = 1; goto done;
                }
                bs[bsp].kind = 0;
                bs[bsp].start_pc = (int)pc;
                bs[bsp].end_pc = jt.end_pos[pc];
                bs[bsp].else_pc = -1;
                bs[bsp].stack_in = *sp;
                bsp++;
                break;
            case 54: /* loop */
                if (bsp >= NB_MAX_NEST) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: nested deeper than %d", f->name, NB_MAX_NEST);
                    trap = 1; goto done;
                }
                bs[bsp].kind = 1;
                bs[bsp].start_pc = (int)pc;
                bs[bsp].end_pc = jt.end_pos[pc];
                bs[bsp].else_pc = -1;
                bs[bsp].stack_in = *sp;
                bsp++;
                break;

            /* branch (br_if): N = labels to skip up; pop cond */
            case 55: {
                NEED(1);
                int32_t cond = POP();
                if (!cond) break;
                if (arg < 0 || arg >= bsp) {   /* a negative label too */
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: branch %d out of range", f->name, arg);
                    trap = 1; goto done;
                }
                int target = bsp - 1 - arg;
                if (bs[target].kind == 1) { /* loop: branch goes to top */
                    pc = (size_t)bs[target].start_pc + 1;
                    /* Pop frames inside */
                    bsp = target + 1;
                } else { /* block/if/else: branch goes past end */
                    pc = (size_t)bs[target].end_pc + 1;
                    bsp = target;
                }
                continue;
            }
            /* jump (br): unconditional */
            case 56: {
                if (arg < 0 || arg >= bsp) {   /* a negative label too */
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: jump %d out of range", f->name, arg);
                    trap = 1; goto done;
                }
                int target = bsp - 1 - arg;
                if (bs[target].kind == 1) {
                    pc = (size_t)bs[target].start_pc + 1;
                    bsp = target + 1;
                } else {
                    pc = (size_t)bs[target].end_pc + 1;
                    bsp = target;
                }
                continue;
            }
            case 57: { /* call */
                uint32_t u = (uint32_t)arg;
                if (u & NB_HOST_BIT) {
                    int hi = (int)(u & ~NB_HOST_BIT);
                    int nh = (int)vlen(prog->hosts);
                    if (hi < 0 || hi >= nh) {
                        snprintf(trap_msg, trap_msg_sz,
                                 "%s: bad host index %d", f->name, hi);
                        trap = 1; goto done;
                    }
                    phost* h = &prog->hosts[hi];
                    if (*sp - sp_base < h->n_params) {
                        snprintf(trap_msg, trap_msg_sz,
                                 "%s: call %s needs %d args",
                                 f->name, h->name, h->n_params);
                        trap = 1; goto done;
                    }
                    if (h->fn) {
                        int r = h->fn(h->user, stack, sp);
                        if (r != 0) {
                            snprintf(trap_msg, trap_msg_sz,
                                     "%s: host %s trapped (%d)",
                                     f->name, h->name, r);
                            trap = 1; goto done;
                        }
                    } else {
                        /* No-op host, drop params, push 0 if returns */
                        *sp -= h->n_params;
                        if (h->returns) PUSH(0);
                    }
                } else {
                    int fi = (int)u;
                    int nf = (int)vlen(prog->funcs);
                    if (fi < 0 || fi >= nf) {
                        snprintf(trap_msg, trap_msg_sz,
                                 "%s: bad func index %d", f->name, fi);
                        trap = 1; goto done;
                    }
                    int32_t inner_ret = 0;
                    int inner_returns = 0;
                    int r = nb_interp_run_func(X, fi, &inner_ret, &inner_returns);
                    if (r != 0) { trap = 1; goto done; }
                    if (inner_returns) PUSH(inner_ret);
                }
                break;
            }
            case 58: /* return */
                goto done_ok;

            /* f32 ops — values stored as i32 bit patterns */
            case 60: case 61: case 62: case 63: { /* fadd/fsub/fmul/fdiv */
                NEED(2);
                int32_t bb = POP(), ab = POP();
                float a, b, r;
                memcpy(&a, &ab, 4); memcpy(&b, &bb, 4);
                switch (op) {
                    case 60: r = a + b; break;
                    case 61: r = a - b; break;
                    case 62: r = a * b; break;
                    default: r = a / b; break;
                }
                int32_t rb;
                memcpy(&rb, &r, 4);
                PUSH(rb);
                break;
            }
            case 64: { /* fneg */
                NEED(1);
                int32_t ab = POP();
                float a; memcpy(&a, &ab, 4);
                a = -a;
                int32_t rb; memcpy(&rb, &a, 4);
                PUSH(rb);
                break;
            }
            case 69: case 76: { /* fabs / fsqrt */
                NEED(1);
                int32_t ab = POP();
                float a; memcpy(&a, &ab, 4);
                a = (op == 69) ? __builtin_fabsf(a) : __builtin_sqrtf(a);
                int32_t rb; memcpy(&rb, &a, 4);
                PUSH(rb);
                break;
            }
            case 77: case 78: { /* fmin / fmax (NaN if either is NaN) */
                NEED(2);
                int32_t bb = POP(), ab = POP();
                float a, b, r;
                memcpy(&a, &ab, 4); memcpy(&b, &bb, 4);
                if (a != a)      r = a;
                else if (b != b) r = b;
                else if (op == 77) r = (a < b) ? a : b;
                else               r = (a > b) ? a : b;
                int32_t rb; memcpy(&rb, &r, 4);
                PUSH(rb);
                break;
            }
            case 65: { /* i2f */
                NEED(1);
                int32_t i = POP();
                float fv = (float)i;
                int32_t rb; memcpy(&rb, &fv, 4);
                PUSH(rb);
                break;
            }
            case 66: { /* f2i */
                NEED(1);
                int32_t fb = POP();
                float fv; memcpy(&fv, &fb, 4);
                /* i32.trunc_sat_f32_s: NaN -> 0, out of range saturates */
                int32_t iv;
                if (fv != fv)                iv = 0;
                else if (fv >= 2147483648.0f) iv = INT32_MAX;
                else if (fv < -2147483648.0f) iv = INT32_MIN;
                else                          iv = (int32_t)fv;
                PUSH(iv);
                break;
            }
            case 70: case 71: case 72: case 73: case 74: case 75: {
                NEED(2);
                int32_t bb = POP(), ab = POP();
                float a, b; memcpy(&a, &ab, 4); memcpy(&b, &bb, 4);
                int r;
                switch (op) {
                    case 70: r = a == b; break;
                    case 71: r = a != b; break;
                    case 72: r = a <  b; break;
                    case 73: r = a >  b; break;
                    case 74: r = a <= b; break;
                    default: r = a >= b; break;
                }
                PUSH(r);
                break;
            }

            default:
                snprintf(trap_msg, trap_msg_sz,
                         "%s: unknown opcode %d at pc=%zu", f->name, op, pc);
                trap = 1; goto done;
        }
        pc += isz;

        #undef POP
        #undef PUSH
        #undef NEED
    }

done_ok:
    /* Function returns top of stack if returns. */
    if (f->returns) {
        if (*sp - sp_base < 1) {
            snprintf(trap_msg, trap_msg_sz,
                     "%s: function declared returns but stack empty",
                     f->name);
            trap = 1;
        } else {
            *out_ret = stack[--(*sp)];
            *out_returns = 1;
        }
    }

done:
    if (trap) rc = 1;
    /* On normal return, drop any leftover values to leave caller's stack
     * in a clean state. */
    if (!trap && *sp > sp_base) *sp = sp_base;
    free(locals);
    X->depth--;
    return rc;
}

/* ─── Public entry ────────────────────────────────────────────────────── */

nb_interp_result
nb_interp_call(nb_program* prog, const char* func_name,
               const int32_t* args, int n_args,
               nb_interp_opts* opts_in) {
    nb_interp_result r = {0};
    nb_interp_opts opts = {0};
    if (opts_in) opts = *opts_in;
    if (opts.stack_capacity <= 0) opts.stack_capacity = 1024;
    if (opts.call_depth_max <= 0) opts.call_depth_max = 256;

    if (!prog || !func_name) {
        r.trapped = 1;
        if (opts_in)
            snprintf(opts_in->trap_msg, sizeof(opts_in->trap_msg),
                     "null prog or func_name");
        return r;
    }
    int fi = find_func(prog, func_name);
    if (fi < 0) {
        r.trapped = 1;
        if (opts_in)
            snprintf(opts_in->trap_msg, sizeof(opts_in->trap_msg),
                     "no such function: %s", func_name);
        return r;
    }

    int32_t* stack = malloc(sizeof(int32_t) * opts.stack_capacity);
    if (!stack) {
        r.trapped = 1;
        if (opts_in)
            snprintf(opts_in->trap_msg, sizeof(opts_in->trap_msg), "OOM");
        return r;
    }
    int sp = 0;
    if (n_args > opts.stack_capacity) {
        free(stack);
        r.trapped = 1;
        return r;
    }
    for (int i = 0; i < n_args; i++) stack[sp++] = args[i];

    int32_t ret = 0;
    int returns = 0;
    char trap_buf[256] = {0};
    nb_exec X;
    memset(&X, 0, sizeof X);
    X.prog = prog;
    X.stack = stack;
    X.stack_end = stack + opts.stack_capacity;
    X.sp = sp;
    X.sp_cap = opts.stack_capacity;
    X.depth_max = opts.call_depth_max;
    X.insn_max = opts.instructions_max;
    X.ilimit = opts.instructions_max > 0 ? opts.instructions_max
                                         : ((int64_t)1 << 62);
    X.trap_msg = trap_buf;
    X.trap_msg_sz = sizeof(trap_buf);
    int rc = nb_interp_run_func(&X, fi, &ret, &returns);
    int insn_count = (int)X.icount;
    free(stack);

    r.trapped = (rc != 0);
    r.returns = returns;
    r.value = ret;
    r.insn_count = insn_count;
    if (opts_in) {
        memcpy(opts_in->trap_msg, trap_buf, sizeof(opts_in->trap_msg));
    }
    return r;
}
