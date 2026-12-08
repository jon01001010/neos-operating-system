/* kernel.c — the trampoline: module registry, dispatch, and the cores.
 *
 * Every call between modules goes through kernel_call. The kernel owns
 * the one thing modules cannot do themselves: running on another core.
 *
 * Cores. Each NB module (MODULE_APP) runs on one core at a time, its
 * `core`. A call into it from another core is queued to that core and
 * the caller waits for the result, running whatever is queued for its
 * own core meanwhile (so calls back into it cannot deadlock). Native
 * services run on the calling core, except those pinned to a core
 * (drawing: core 0). The kernel decides the placement (kernel_balance):
 * core 0 keeps the session and drawing; a heavy module gets a spare core
 * to itself; light modules share the remaining cores. A module moves
 * only while nothing of it runs or waits in a queue.
 *
 * Locks. One recursive lock (the kernel lock) is held while C service
 * code runs: native functions, the module table, the loader. It is
 * never held while NB code runs, nor while a core waits for another, so
 * modules on different cores run in parallel and only their service
 * calls take turns.
 *
 * Built for the host as well (the native tests): there everything runs
 * on one core and none of the SMP code is used.
 */

#include "kernel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ─── Tunables ────────────────────────────────────────────────────────── */

/* The tables grow as modules are registered (made for 5000 installed
 * modules, a few hundred loaded at a time): these are the starting sizes
 * and the most they may grow to. Hashes stay at most half full. */
#define K_MODS_START    256
#define K_MAX_MODULES   8192
#define K_FNS_START     2048
#define K_MAX_FNS_TOTAL 131072
#define K_HASH_START    4096   /* power of two */
#define K_MAX_ARGS      16
#define K_POSTS         4      /* posted calls a module may have pending */
#define K_QUEUE         512    /* per-core call queue (power of two) */

/* A module that keeps a core busier than this (percent, measured over
 * the last balance period) is heavy and gets a core to itself. It goes
 * back to light below half of it. */
#define K_HEAVY_PCT     25
#define K_BALANCE_MS    2000

/* Calls a second a module outside the system's domain may make, at most
 * (see account; measured: the busiest app, sysinfo, peaks at 150/s). */
#define K_FOREIGN_BUDGET 1000

/* Counting and clamps (see "Counting and clamps" below). */
#define K_RATE          6      /* seconds kept: this one and the 5 before */
#define K_MAX_DEPTH      32      /* calls into modules nested on one core */
#include "gate_core.h"
#define K_TOP           8      /* most-called functions kept per module */
#define K_ALLOW         32     /* allow list of a hard-clamped module */
#define K_SAID          16     /* refusals said on serial, per module */
#define K_FNAME         32

/* ─── This core ───────────────────────────────────────────────────────── */

#if !__STDC_HOSTED__ && defined(__aarch64__)
static inline int core_id(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(v));
    return (int)(v & 3);
}
static inline void cpu_wfe(void) { __asm__ volatile("wfe"); }
static inline void cpu_sev(void) { __asm__ volatile("dsb ish\n sev"); }
static inline uint64_t now_ticks(void) {
    uint64_t v; __asm__ volatile("mrs %0, cntpct_el0" : "=r"(v)); return v;
}
static inline uint64_t tick_hz(void) {
    uint64_t v; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v)); return v;
}
#else
static inline int core_id(void) { return 0; }
static inline void cpu_wfe(void) { }
static inline void cpu_sev(void) { }
static inline uint64_t now_ticks(void) { return 0; }
static inline uint64_t tick_hz(void) { return 0; }
#endif

/* ─── Internal types ──────────────────────────────────────────────────── */

struct module_entry;

/* One of the functions a module calls most. */
typedef struct { uint32_t h, n; char name[K_FNAME]; } ktop;
/* A clamp: the level, the calls-per-second budget, the allow list
 * (names; one ending in '*' is a prefix). */
typedef struct {
    int    level, budget, n_allow;
    char (*allow)[K_FNAME];      /* malloc'd when first used */
} kclamp;

/* One call handed to another core. A synchronous call's request lives on
 * the caller's stack; a posted call's in its module (post[]). */
typedef struct kreq {
    struct module_entry* m;
    char            fn[48];
    wasm_val        args[K_MAX_ARGS];
    int             n_args;
    wasm_val        res;
    int             want_result;
    kernel_prep_fn  prep;
    void*           prep_user;
    void*           ctx;        /* the caller's context (kernel_ctx_slot) */
    struct module_entry* posted;/* root of the posted call it belongs to */
    struct module_entry* from;  /* the module that made the call */
    int             is_post;
    volatile int    state;      /* 0 free, 1 queued, 2 running, 3 done */
    int             rc;
} kreq;

typedef struct fn_entry {
    char*       name;       /* owned */
    char*       module;     /* borrowed pointer into module_entry.name */
    wasm_type*  params;     /* owned, may be NULL if n_params == 0 */
    int         n_params;
    wasm_type   ret;
    native_fn   fn_ptr;     /* native modules */
    uint32_t    wasm_index; /* app modules */
    void*       user;       /* passed to fn_ptr / wasm invoker */
    struct module_entry* mod; /* back-pointer for fast state check */
    uint32_t    h;          /* FNV-1a of name (the counters key by it) */
    int         writes;     /* a call changes the provider's file (`writes:`) */
    uint8_t     share_all;  /* a system function every domain (but 0) may call */
    uint8_t     n_share;    /* or these domains (kernel_share) */
    uint32_t    share[K_SHARE_MAX];
    struct fn_entry* hash_next;
    struct fn_entry* name_next;   /* k->nhash chain: by function name only */
    uint32_t    seq;        /* registration order (kernel_provider's first) */
} fn_entry;

/* Module entries are allocated once and never move: a request in a
 * queue may point at one after the module was unregistered. */
typedef struct module_entry {
    char*        name;       /* owned */
    module_kind  kind;
    module_state state;
    void*        handle;     /* opaque per kind */
    int          n_functions;
    int          live;       /* in the table */
    /* Cores */
    int          core;       /* apps: where it runs; natives: -1 or pinned */
    int          pinned;
    int          hint_core;  /* `// core: N`, -1 if none */
    int          hint_heavy; /* `// load: heavy` */
    int          heavy;
    int          busy;       /* calls running (nested ones count) */
    int          queued;     /* calls waiting in a queue */
    uint64_t     ticks, ticks_seen;   /* time it ran, in counter ticks */
    int          load;       /* percent of a core, last period */
    int          post_rc;    /* a posted call that failed, reported once */
    kreq         post[K_POSTS];
    /* Counting (under the kernel lock). A call is counted where it is
     * made, on the caller's core: the caller is the module running there
     * (g_cur), none for the C boot loop. */
    int          id;         /* stable: its bit in others' reach[] */
    int          relay;      /* its functions only pass a call on (host_call) */
    uint32_t     born;       /* second it was registered */
    uint32_t     n_out, n_in, n_refused, n_foreign;
    uint32_t     n_fault;    /* its calls that stopped (a trap, out of budget) */
    krate        r_out, r_in;
    int          reach_n;    /* distinct modules it has called */
    uint32_t*    reach;      /* bits by module id, grown as it calls */
    int          reach_w;    /* words in reach */
    ktop         top[K_TOP];
    kclamp       cl;
    uint32_t     said[K_SAID];   /* refusals already said on serial */
    int          n_said;
    uint32_t     domain;     /* see "Domains" in kernel.h; 0 nobody */
    struct module_entry* name_next;   /* k->mhash chain */
} module_entry;

struct kernel {
    module_entry** mods;         /* grown; entries themselves never move */
    int          n_mods, cap_mods;
    module_entry** gone;         /* unregistered, kept for reuse */
    int          n_gone, cap_gone;

    fn_entry**   fns;            /* dense list; the entries never move */
    int          n_fns, cap_fns;
    uint32_t     fn_seq;

    fn_entry**   hash;           /* by module and function name */
    fn_entry**   nhash;          /* by function name (kernel_provider) */
    module_entry** mhash;        /* modules by name */
    uint32_t     hash_size;      /* power of two, all three */

    wasm_invoke_fn   wasm_invoker;
    void*            wasm_runtime_ctx;

    kernel_event_cb  event_cb;
    void*            event_user;

    kernel_post_cb   post_cb;

    uint32_t         gen;       /* kernel_generation */

    uint64_t         bal_t;
    int              bal_dirty;
    int*             bal_want;  /* kernel_balance's working space, grown */
    module_entry**   bal_of;
    int              bal_cap, bal_cap2;
    uint32_t         bal_sig;

    int              n_ids;     /* module entries made so far */
    uint32_t         dom_seed;  /* kernel_new_domain */
    uint32_t         dom_count;
    uint32_t         sys_dom;   /* this boot's system domain */
    kclamp           new_cl;    /* the clamp a module is registered with */
};

static uint32_t mix32(uint32_t x);
static uint32_t pick_domain(kernel_t* k);

/* ─── Cores, locks, queues ────────────────────────────────────────────── */

volatile int g_kernel_smp;              /* >1 core running */
static int   g_ncores = 1;
static int   g_core_ids[K_MAX_CORES] = { 0 };
static kernel_t* volatile g_kernel;

typedef struct { int v; volatile int owner; int depth; } rlock;
static rlock g_klock = { 0, -1, 0 };

static void spin_lock(int* v) {
    while (__atomic_exchange_n(v, 1, __ATOMIC_ACQUIRE))
        while (__atomic_load_n(v, __ATOMIC_RELAXED)) cpu_wfe();
}
static void spin_unlock(int* v) {
    __atomic_store_n(v, 0, __ATOMIC_RELEASE);
    cpu_sev();
}

static void klock_acquire(int me) {
    if (g_klock.owner == me) { g_klock.depth++; return; }
    if (g_kernel_smp) spin_lock(&g_klock.v);
    g_klock.owner = me;
    g_klock.depth = 1;
}
static void klock_release(void) {
    if (--g_klock.depth > 0) return;
    g_klock.owner = -1;
    if (g_kernel_smp) spin_unlock(&g_klock.v);
}
/* Let go of the lock completely (however deep this core holds it) and
 * take it back later at the same depth. */
static int klock_drop(int me) {
    if (g_klock.owner != me) return 0;
    int d = g_klock.depth;
    g_klock.depth = 1;
    klock_release();
    return d;
}
static void klock_take(int me, int d) {
    if (!d) return;
    klock_acquire(me);
    g_klock.depth = d;
}

void kernel_lock(void)   { klock_acquire(core_id()); }
void kernel_unlock(void) { klock_release(); }

/* Per-core state. */
static void*         g_ctx[K_MAX_CORES];     /* caller context (loader) */
static module_entry* g_posted[K_MAX_CORES];  /* root of the posted call running */
static module_entry* g_from[K_MAX_CORES];    /* who called the module running */
static module_entry* g_cur[K_MAX_CORES];     /* module whose time is counted */
static uint64_t      g_since[K_MAX_CORES];

static struct {
    kreq*    ring[K_QUEUE];
    unsigned head, tail;
    int      lock;
} g_q[K_MAX_CORES];

static int qpush(int core, kreq* r) {
    int ok = 0;
    spin_lock(&g_q[core].lock);
    if (g_q[core].tail - g_q[core].head < K_QUEUE) {
        g_q[core].ring[g_q[core].tail++ & (K_QUEUE - 1)] = r;
        ok = 1;
    }
    spin_unlock(&g_q[core].lock);
    return ok;
}
static kreq* qpop(int core) {
    kreq* r = NULL;
    if (__atomic_load_n(&g_q[core].head, __ATOMIC_RELAXED) ==
        __atomic_load_n(&g_q[core].tail, __ATOMIC_RELAXED)) return NULL;
    spin_lock(&g_q[core].lock);
    if (g_q[core].head != g_q[core].tail)
        r = g_q[core].ring[g_q[core].head++ & (K_QUEUE - 1)];
    spin_unlock(&g_q[core].lock);
    return r;
}

/* Charge the time since the last switch to the module that ran, and
 * count from now for `to`. */
static volatile int g_bal_ran;   /* an app ran since the last balance pass */
static void acct_switch(int me, module_entry* to) {
    uint64_t t = now_ticks();
    module_entry* c = g_cur[me];
    if (c) {
        c->ticks += t - g_since[me];
        if (c->kind == MODULE_APP && !c->pinned) g_bal_ran = 1;   /* one that may move */
    }
    g_cur[me] = to;
    g_since[me] = t;
}

void kernel_set_cores(const int* ids, int n) {
    if (n < 1) n = 1;
    if (n > K_MAX_CORES) n = K_MAX_CORES;
    for (int i = 0; i < n; i++) g_core_ids[i] = ids[i];
    g_ncores = n;
    g_kernel_smp = n > 1;
}
int kernel_cores(void)        { return g_ncores; }
int kernel_core_id(void)      { return core_id(); }
void** kernel_ctx_slot(void)  { return &g_ctx[core_id()]; }

const char* kernel_posted_module(void) {
    module_entry* m = g_posted[core_id()];
    return m ? m->name : NULL;
}

/* ─── Last error (per core) ───────────────────────────────────────────── */

static char g_err[K_MAX_CORES][256];

const char* kernel_last_error(void) {
    const char* e = g_err[core_id()];
    return e[0] ? e : "";
}
void kernel_set_last_error(const char* msg) {
    char* e = g_err[core_id()];
    if (!msg) { e[0] = 0; return; }
    size_t n = strlen(msg);
    if (n >= sizeof(g_err[0])) n = sizeof(g_err[0]) - 1;
    memcpy(e, msg, n);
    e[n] = 0;
}

/* ─── strerror ────────────────────────────────────────────────────────── */

const char* kernel_strerror(int code) {
    switch (code) {
        case K_OK:                  return "ok";
        case K_ERR_NO_SUCH_MODULE:  return "no such module";
        case K_ERR_NO_SUCH_FN:      return "no such function";
        case K_ERR_DUPLICATE:       return "duplicate registration";
        case K_ERR_NOT_READY:       return "module not ready";
        case K_ERR_MODULE_DEAD:     return "module is dead";
        case K_ERR_DRIVER_CRASHED:  return "driver crashed";
        case K_ERR_BAD_ARGS:        return "bad arguments";
        case K_ERR_TRAP:            return "wasm trap";
        case K_ERR_OOM:             return "out of memory";
        case K_ERR_INTERNAL:        return "internal error";
        case K_ERR_REFUSED:         return "refused by its clamp";
        case K_ERR_TOO_DEEP:        return "calls nested too deep";
        default:                    return "unknown error";
    }
}

/* ─── Hashing — FNV-1a 32-bit on "module.fn" without allocation ──────── */

static uint32_t hash_pair(const char* mod, const char* fn) {
    uint32_t h = 2166136261u;
    for (const char* p = mod; *p; p++) { h ^= (uint8_t)*p; h *= 16777619u; }
    h ^= (uint8_t)'.'; h *= 16777619u;
    for (const char* p = fn;  *p; p++) { h ^= (uint8_t)*p; h *= 16777619u; }
    return h;
}

static uint32_t hash_str(const char* s) {
    uint32_t h = 2166136261u;
    for (const char* p = s; *p; p++) { h ^= (uint8_t)*p; h *= 16777619u; }
    return h;
}

static fn_entry* hash_lookup(kernel_t* k, const char* mod, const char* fn) {
    uint32_t h = hash_pair(mod, fn) & (k->hash_size - 1);
    for (fn_entry* e = k->hash[h]; e; e = e->hash_next) {
        if (strcmp(e->module, mod) == 0 && strcmp(e->name, fn) == 0)
            return e;
    }
    return NULL;
}

static void hash_insert(kernel_t* k, fn_entry* e) {
    uint32_t h = hash_pair(e->module, e->name) & (k->hash_size - 1);
    e->hash_next = k->hash[h];
    k->hash[h] = e;
    h = hash_str(e->name) & (k->hash_size - 1);
    e->name_next = k->nhash[h];
    k->nhash[h] = e;
}

static void mhash_insert(kernel_t* k, module_entry* m) {
    uint32_t h = hash_str(m->name) & (k->hash_size - 1);
    m->name_next = k->mhash[h];
    k->mhash[h] = m;
}

static void mhash_remove(kernel_t* k, module_entry* m) {
    module_entry** p = &k->mhash[hash_str(m->name) & (k->hash_size - 1)];
    while (*p && *p != m) p = &(*p)->name_next;
    if (*p) *p = m->name_next;
}

static void hash_remove(kernel_t* k, fn_entry* e) {
    fn_entry** p = &k->hash[hash_pair(e->module, e->name) & (k->hash_size - 1)];
    while (*p && *p != e) p = &(*p)->hash_next;
    if (*p) *p = e->hash_next;
    p = &k->nhash[hash_str(e->name) & (k->hash_size - 1)];
    while (*p && *p != e) p = &(*p)->name_next;
    if (*p) *p = e->name_next;
}

/* Room for `want` modules and functions: the arrays doubled, the hashes
 * kept at most half full. K_OK or K_ERR_OOM (nothing changed). */
static int grow(void** p, int* cap, int want, int start, int max, size_t each) {
    if (want <= *cap) return K_OK;
    int n = *cap ? *cap : start;
    while (n < want) n *= 2;
    if (n > max) n = max;
    if (n < want) return K_ERR_OOM;
    void* q = realloc(*p, each * (size_t)n);
    if (!q) return K_ERR_OOM;
    *p = q;
    *cap = n;
    return K_OK;
}

static int tables_room(kernel_t* k, int mods, int fns) {
    if (grow((void**)&k->mods, &k->cap_mods, mods, K_MODS_START, K_MAX_MODULES, sizeof(module_entry*)) ||
        grow((void**)&k->fns, &k->cap_fns, fns, K_FNS_START, K_MAX_FNS_TOTAL, sizeof(fn_entry*)))
        return K_ERR_OOM;
    uint32_t need = k->hash_size ? k->hash_size : K_HASH_START;
    while (need < 2u * (uint32_t)(mods > fns ? mods : fns)) need *= 2;
    if (need != k->hash_size) {
        fn_entry** h = (fn_entry**)calloc(need, sizeof *h);
        fn_entry** nh = (fn_entry**)calloc(need, sizeof *nh);
        module_entry** mh = (module_entry**)calloc(need, sizeof *mh);
        if (!h || !nh || !mh) {
            free(h); free(nh); free(mh);
            return K_ERR_OOM;
        }
        free(k->hash); free(k->nhash); free(k->mhash);
        k->hash = h; k->nhash = nh; k->mhash = mh;
        k->hash_size = need;
        for (int i = 0; i < k->n_mods; i++) mhash_insert(k, k->mods[i]);
        for (int i = 0; i < k->n_fns; i++) hash_insert(k, k->fns[i]);
    }
    return K_OK;
}

/* Mark that c has called m. */
static void reach_mark(module_entry* c, int id) {
    int w = id >> 5;
    if (w >= c->reach_w) {
        int n = c->reach_w ? c->reach_w : 4;
        while (n <= w) n *= 2;
        uint32_t* r = (uint32_t*)realloc(c->reach, sizeof(uint32_t) * (size_t)n);
        if (!r) return;                   /* not counted; nothing else lost */
        memset(r + c->reach_w, 0, sizeof(uint32_t) * (size_t)(n - c->reach_w));
        c->reach = r;
        c->reach_w = n;
    }
    if (!(c->reach[w] & (1u << (id & 31)))) {
        c->reach[w] |= 1u << (id & 31);
        c->reach_n++;
    }
}

/* ─── Domains (see kernel.h) ──────────────────────────────────────────── */

/* The domain of the code running on core me: its module's; C code (no
 * module running) is the system. */
static uint32_t caller_domain(kernel_t* k, int me) {
    return g_cur[me] ? g_cur[me]->domain : k->sys_dom;
}

/* Can the code running on core me call function e? */
static int fn_visible(kernel_t* k, const fn_entry* e, int me) {
#ifdef NEOS_DOMAINS_OFF
    /* a test build only: every function visible, as before domains */
    (void)k; (void)e; (void)me;
    return 1;
#endif
    return gate_visible(caller_domain(k, me), k->sys_dom,
                        g_cur[me] && e->mod == g_cur[me], e->mod->domain,
                        e->share_all, e->n_share, e->share);
}

/* ─── Module table helpers ────────────────────────────────────────────── */

static module_entry* find_module(kernel_t* k, const char* name) {
    if (!k->hash_size) return NULL;
    for (module_entry* m = k->mhash[hash_str(name) & (k->hash_size - 1)]; m; m = m->name_next)
        if (strcmp(m->name, name) == 0) return m;
    return NULL;
}

static int module_idle(const module_entry* m) {
    if (m->busy || m->queued) return 0;
    for (int i = 0; i < K_POSTS; i++) if (m->post[i].state) return 0;
    return 1;
}

static void fire(kernel_t* k, kernel_event ev, const char* mod, const char* reason) {
    if (k->event_cb) k->event_cb(k->event_user, ev, mod, reason);
}

/* ─── Counting and clamps ─────────────────────────────────────────────
 * Every call is counted where it is made, under the kernel lock: for
 * the caller (the module running on this core) the calls it made, how
 * many per second, the distinct modules it reached and the functions it
 * calls most; for the callee the calls it received. Host services that
 * only pass a call on (host_call, host_post: `relay`) are not counted
 * themselves; the call they pass on is, for the same caller.
 *
 * A clamp limits what a module may do. The kernel checks it on every
 * call the module makes (one comparison while it is open):
 *   open     anything
 *   limited  at most `budget` calls in any one second; a call over it
 *            fails at once (it does not wait: a waiting caller would
 *            hold its core, the desktop's included)
 *   own      as limited (if it has a budget), and it may change no
 *            other module's file: host_sys refuses the write
 *            (kernel_write_check), and a call to a function its
 *            provider declares `writes:` is refused
 *   hard     as own, and only the functions on its allow list
 * A refused call fails with K_ERR_REFUSED, is counted, and is said on
 * serial once per module and function. Who may be clamped how is not
 * decided here: a module (the guard) sets the clamps. A clamped module
 * cannot change any clamp. */

/* The second of the generic timer; a division only when a second has
 * passed. Kernel lock held. */
static uint64_t g_hz, g_sec_end;
static uint32_t g_sec;
static uint32_t k_sec(void) {
    if (!g_hz && !(g_hz = tick_hz())) return 0;
    uint64_t t = now_ticks();
    if (t >= g_sec_end) {
        g_sec = (uint32_t)(t / g_hz);
        g_sec_end = ((uint64_t)g_sec + 1) * g_hz;
    }
    return g_sec;
}

static uint32_t fnv(const char* s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) { h ^= (uint8_t)*s; h *= 16777619u; }
    return h;
}

/* Bring the buckets up to second s. */
/* Calls per second over the K_RATE-1 whole seconds before this one. */
static int rate_avg(krate* r, uint32_t s) {
    rate_roll(r, s);
    uint32_t t = 0;
    for (int i = 0; i < K_RATE; i++) if ((uint32_t)i != s % K_RATE) t += r->n[i];
    return (int)(t / (K_RATE - 1));
}

static void clamp_copy(kclamp* to, const kclamp* from) {
    free(to->allow);
    *to = *from;
    to->allow = NULL;
    if (from->n_allow && (to->allow = malloc(sizeof(*to->allow) * K_ALLOW)) != NULL)
        memcpy(to->allow, from->allow, sizeof(*to->allow) * (size_t)from->n_allow);
    else to->n_allow = 0;
}

static int clamp_allows(const kclamp* c, const char* fn) {
    for (int i = 0; i < c->n_allow; i++) {
        const char* p = c->allow[i];
        size_t n = strlen(p);
        if (n && p[n - 1] == '*' ? strncmp(fn, p, n - 1) == 0 : strcmp(fn, p) == 0)
            return 1;
    }
    return 0;
}

static const char* g_level_name[] = { "open", "limited", "own", "hard" };

/* Goes up when something happens that a policy module may want to look
 * at: a refusal, a clamp changed (modules registered and unregistered
 * move k->gen). Calls themselves do not move it. */
static uint32_t g_kevents;

/* Count a refusal; say it on serial the first time for this function. */
static void refuse(module_entry* c, uint32_t h, const char* what, const char* why) {
    c->n_refused++;
    g_kevents++;
    for (int i = 0; i < c->n_said; i++) if (c->said[i] == h) return;
    if (c->n_said < K_SAID) c->said[c->n_said++] = h;
    else if (c->n_said++ == K_SAID) { printf("[clamp] %s: more refusals, not said\n", c->name); return; }
    else return;
    if (!strcmp(why, "domain"))
        printf("[domain] %s: %s refused\n", c->name, what);
    else
        printf("[clamp] %s: %s refused (%s%s%s)\n", c->name, what,
               g_level_name[c->cl.level], why[0] ? ", " : "", why);
}

/* The call e from the module running on this core: check its clamp and
 * count it. K_OK, or K_ERR_REFUSED. Kernel lock held. */
static int account(fn_entry* e, int me) {
    module_entry* m = e->mod;
    if (m->relay) return K_OK;
    module_entry* c = g_cur[me];
    uint32_t s = k_sec();
    /* A module not in the system's domain is always held to at most
     * K_FOREIGN_BUDGET calls a second, whatever its clamp says (the
     * guard's clamps are for the system's own modules). */
    if (c) {
        int why = gate_rate(c && g_kernel && c->domain != g_kernel->sys_dom,
                            c->cl.level, c->cl.budget, &c->r_out, s);
        if (why == 1) { refuse(c, e->h, e->name, "foreign budget"); return K_ERR_REFUSED; }
        if (why == 2) {
            char w[24];
            snprintf(w, sizeof w, "%d/s", c->cl.budget);
            refuse(c, e->h, e->name, w);
            return K_ERR_REFUSED;
        }
    }
    if (c && c->cl.level) {
        if (c->cl.level >= K_CLAMP_OWN && e->writes && m != c) {
            refuse(c, e->h, e->name, "writes another module");
            return K_ERR_REFUSED;
        }
        if (c->cl.level >= K_CLAMP_HARD && !clamp_allows(&c->cl, e->name)) {
            refuse(c, e->h, e->name, "not allowed");
            return K_ERR_REFUSED;
        }
    }
    m->n_in++;
    rate_roll(&m->r_in, s);
    m->r_in.n[s % K_RATE]++;
    if (!c) return K_OK;
    c->n_out++;
    rate_roll(&c->r_out, s);
    c->r_out.n[s % K_RATE]++;
    if (e->writes && m != c) c->n_foreign++;
    if (m != c) reach_mark(c, m->id);
    /* The functions it calls most: a hit, a free slot, or the least
     * counted one taken over (its count carried on, so the counts are
     * exact while a module calls at most K_TOP functions). */
    ktop* low = &c->top[0];
    for (int i = 0; i < K_TOP; i++) {
        ktop* t = &c->top[i];
        if (t->n && t->h == e->h) { t->n++; return K_OK; }
        if (t->n < low->n) low = t;
    }
    low->h = e->h;
    low->n++;
    snprintf(low->name, sizeof low->name, "%s", e->name);
    return K_OK;
}

/* ─── Lifecycle ───────────────────────────────────────────────────────── */

kernel_t* kernel_create(void) {
    kernel_t* k = (kernel_t*)calloc(1, sizeof(kernel_t));
    if (k && tables_room(k, 1, 1) != K_OK) { free(k); k = NULL; }
    if (k) {
        k->bal_t = now_ticks();
        k->dom_seed = (uint32_t)(uintptr_t)k ^ (uint32_t)k->bal_t;
        k->sys_dom = pick_domain(k);    /* made anew by kernel_domain_seed */
        g_kernel = k; cpu_sev();
    }
    return k; /* NULL on OOM is fine */
}

void kernel_destroy(kernel_t* k) {
    if (!k) return;
    for (int i = 0; i < k->n_fns; i++) {
        free(k->fns[i]->name);
        free(k->fns[i]->params);
        free(k->fns[i]);
    }
    for (int i = 0; i < k->n_mods; i++) { free(k->mods[i]->name); free(k->mods[i]->cl.allow); free(k->mods[i]->reach); free(k->mods[i]); }
    for (int i = 0; i < k->n_gone; i++) { free(k->gone[i]->name); free(k->gone[i]->cl.allow); free(k->gone[i]->reach); free(k->gone[i]); }
    free(k->new_cl.allow);
    free(k->mods); free(k->gone); free(k->fns);
    free(k->hash); free(k->nhash); free(k->mhash);
    free(k->bal_want); free(k->bal_of);
    if (g_kernel == k) g_kernel = NULL;
    free(k);
}

void kernel_set_wasm_invoker(kernel_t* k, wasm_invoke_fn fn, void* ctx) {
    if (!k) return;
    k->wasm_invoker = fn;
    k->wasm_runtime_ctx = ctx;
}

void kernel_set_event_cb(kernel_t* k, kernel_event_cb cb, void* user) {
    if (!k) return;
    k->event_cb = cb;
    k->event_user = user;
}

void kernel_set_post_cb(kernel_t* k, kernel_post_cb cb) {
    if (k) k->post_cb = cb;
}

/* ─── Registration ────────────────────────────────────────────────────── */

static int register_locked(kernel_t* k, const char* name, module_kind kind,
                           void* handle) {
    if (find_module(k, name)) return K_ERR_DUPLICATE;
    if (tables_room(k, k->n_mods + 1, k->n_fns) != K_OK) {
        kernel_set_last_error("module table full");
        return K_ERR_OOM;
    }

    /* Reuse an unregistered entry nothing points at any more. */
    module_entry* m = NULL;
    int id = -1;
    for (int i = 0; i < k->n_gone; i++) {
        if (module_idle(k->gone[i])) {
            m = k->gone[i];
            k->gone[i] = k->gone[--k->n_gone];
            free(m->name);
            free(m->cl.allow);
            free(m->reach);
            id = m->id;
            /* Whoever reached the old module has not reached this one. */
            for (int j = 0; j < k->n_mods; j++) {
                module_entry* o = k->mods[j];
                if ((id >> 5) < o->reach_w && (o->reach[id >> 5] & (1u << (id & 31)))) {
                    o->reach[id >> 5] &= ~(1u << (id & 31));
                    o->reach_n--;
                }
            }
            break;
        }
    }
    if (!m) {
        m = (module_entry*)malloc(sizeof(module_entry));
        if (!m) return K_ERR_OOM;
        id = k->n_ids++;
    }
    memset(m, 0, sizeof *m);
    m->id = id;
    m->name = strdup(name);
    if (!m->name) { free(m); return K_ERR_OOM; }
    m->born = k_sec();
    clamp_copy(&m->cl, &k->new_cl);
    m->kind = kind;
    m->state = MS_LOADING;
    m->handle = handle;
    m->live = 1;
    m->core = kind == MODULE_APP ? 0 : -1;
    /* the kernel's services (C code) are the system; an NB module starts
     * with nobody's rights until it is placed (fails safe) */
    m->domain = kind == MODULE_APP ? K_DOMAIN_NOBODY : k->sys_dom;
    m->hint_core = -1;
    k->mods[k->n_mods++] = m;
    mhash_insert(k, m);
    k->bal_dirty = 1;

    fire(k, KEV_REGISTERED, name, NULL);
    return K_OK;
}

int kernel_register_module(kernel_t* k, const char* name, module_kind kind,
                           void* handle) {
    if (!k || !name) return K_ERR_BAD_ARGS;
    klock_acquire(core_id());
    int rc = register_locked(k, name, kind, handle);
    klock_release();
    return rc;
}

static int register_fn_locked(kernel_t* k,
                              const char* module, const char* fn,
                              const wasm_type* params, int n_params,
                              wasm_type ret, native_fn fn_ptr,
                              uint32_t wasm_index, void* user) {
    module_entry* m = find_module(k, module);
    if (!m) return K_ERR_NO_SUCH_MODULE;
    if (hash_lookup(k, module, fn)) return K_ERR_DUPLICATE;
    if (tables_room(k, k->n_mods, k->n_fns + 1) != K_OK) {
        kernel_set_last_error("function table full");
        return K_ERR_OOM;
    }

    fn_entry* e = (fn_entry*)calloc(1, sizeof *e);
    if (!e) return K_ERR_OOM;
    e->name = strdup(fn);
    if (!e->name) { free(e); return K_ERR_OOM; }
    e->module = m->name; /* borrow from module entry */
    e->n_params = n_params;
    if (n_params > 0) {
        e->params = (wasm_type*)malloc(sizeof(wasm_type) * n_params);
        if (!e->params) { free(e->name); free(e); return K_ERR_OOM; }
        memcpy(e->params, params, sizeof(wasm_type) * n_params);
    } else {
        e->params = NULL;
    }
    e->ret = ret;
    e->fn_ptr = fn_ptr;
    e->wasm_index = wasm_index;
    e->user = user;
    e->mod = m;
    e->h = fnv(fn);
    e->writes = 0;
    e->share_all = 0;
    e->n_share = 0;
    e->hash_next = NULL;
    e->seq = k->fn_seq++;

    hash_insert(k, e);
    k->fns[k->n_fns++] = e;
    k->gen++;
    m->n_functions++;
    return K_OK;
}

int kernel_register_function(kernel_t* k,
                             const char* module, const char* fn,
                             const wasm_type* params, int n_params,
                             wasm_type ret,
                             native_fn fn_ptr,
                             uint32_t wasm_index,
                             void* user) {
    if (!k || !module || !fn) return K_ERR_BAD_ARGS;
    if (n_params < 0 || n_params > K_MAX_ARGS || (n_params > 0 && !params))
        return K_ERR_BAD_ARGS;
    klock_acquire(core_id());
    int rc = register_fn_locked(k, module, fn, params, n_params, ret,
                                fn_ptr, wasm_index, user);
    klock_release();
    return rc;
}

int kernel_mark_ready(kernel_t* k, const char* name) {
    if (!k || !name) return K_ERR_BAD_ARGS;
    klock_acquire(core_id());
    int rc = K_OK;
    module_entry* m = find_module(k, name);
    if (!m) rc = K_ERR_NO_SUCH_MODULE;
    else if (m->state == MS_DEAD) rc = K_ERR_MODULE_DEAD;
    else {
        m->state = MS_READY;
        fire(k, KEV_READY, name, NULL);
    }
    klock_release();
    return rc;
}

int kernel_unregister_module(kernel_t* k, const char* name) {
    if (!k || !name) return K_ERR_BAD_ARGS;
    int me = core_id();
    klock_acquire(me);
    module_entry* m = find_module(k, name);
    if (!m) { klock_release(); return K_ERR_NO_SUCH_MODULE; }
    /* Not while it runs on another core or has calls waiting for it. */
    int posts = 0;
    for (int i = 0; i < K_POSTS; i++) if (m->post[i].state) posts++;
    if (m->queued || posts || (m->busy && m->core != me && g_kernel_smp)) {
        kernel_set_last_error("module is busy on another core");
        klock_release();
        return K_ERR_NOT_READY;
    }

    /* Take its functions out of the hash chains and the dense list (the
     * other entries do not move). */
    int w = 0;
    for (int r = 0; r < k->n_fns; r++) {
        if (k->fns[r]->mod == m) {
            hash_remove(k, k->fns[r]);
            free(k->fns[r]->name);
            free(k->fns[r]->params);
            free(k->fns[r]);
        } else {
            if (w != r) k->fns[w] = k->fns[r];
            w++;
        }
    }
    k->n_fns = w;

    /* The entry itself stays allocated (a queued request may still point
     * at it) and is reused by a later registration. */
    int idx = 0;
    while (k->mods[idx] != m) idx++;
    for (int i = idx; i < k->n_mods - 1; i++) k->mods[i] = k->mods[i + 1];
    k->n_mods--;
    mhash_remove(k, m);
    m->live = 0;
    m->state = MS_DEAD;
    if (grow((void**)&k->gone, &k->cap_gone, k->n_gone + 1, K_MODS_START, K_MAX_MODULES * 4,
             sizeof(module_entry*)) == K_OK)
        k->gone[k->n_gone++] = m;
    k->bal_dirty = 1;
    k->gen++;

    fire(k, KEV_UNREGISTERED, name, NULL);
    klock_release();
    return K_OK;
}

/* ─── Dispatch ────────────────────────────────────────────────────────── */

static int check_call(const fn_entry* e, int n_args) {
    const module_entry* m = e->mod;
    if (m->state == MS_DEAD)     return K_ERR_MODULE_DEAD;
    if (m->state == MS_LOADING)  return K_ERR_NOT_READY;
    if (m->state == MS_DEGRADED && m->kind == MODULE_DRIVER_OOP)
        return K_ERR_DRIVER_CRASHED;
    if (e->n_params != n_args) return K_ERR_BAD_ARGS;
    return K_OK;
}

/* Run the call on this core. Called and returns with the kernel lock
 * held; an NB module runs with it let go. */
/* ─── How deep calls nest ─────────────────────────────────────────────
 * Every call into an NB module runs a fresh interpreter on the calling
 * core's C stack, so modules calling each other (or a plan running
 * itself) nest without end and run the stack down into the kernel's
 * data. Two guards, per core: at most K_MAX_DEPTH calls into modules
 * nested on it, and never closer than K_STACK_RESERVE to the bottom of
 * its stack (the interpreter checks the same before each NB call, through
 * nb_stack_low). Over either, the call fails with K_ERR_TOO_DEEP. The
 * deepest level reached is said on serial when it grows past 8. */
#define K_STACK_RESERVE  (128 * 1024)
static int g_depth[K_MAX_CORES];
static int g_depth_max;
/* The calls in progress on each core, outermost first: kernel_call_path
 * writes them out (a crash note says what was running). One store a call. */
static fn_entry* g_path[K_MAX_CORES][K_MAX_DEPTH];

#if !__STDC_HOSTED__ && defined(__aarch64__)
extern char __stack_bottom[], __stack2_top[], __stack2_size[];
/* 1 when this core's stack has less than K_STACK_RESERVE left. Core 0's
 * stack is __stack_bottom..__stack_top; core n's top is __stack2_top -
 * (n - 1) * __stack2_size (arch/arm64/link.ld). */
static int kstack_low(void) {
    uintptr_t sp, floor;
    __asm__ volatile("mov %0, sp" : "=r"(sp));
    int me = core_id();
    if (me == 0) floor = (uintptr_t)__stack_bottom;
    else floor = (uintptr_t)__stack2_top - (uintptr_t)(me - 1) * (uintptr_t)__stack2_size
                 - (uintptr_t)__stack2_size;
    return sp < floor + K_STACK_RESERVE;
}
/* The interpreter's hook (nb/nb_interp.c has a weak one returning 0). */
int nb_stack_low(void) { return kstack_low(); }
#else
static int kstack_low(void) { return 0; }
#endif

static int run_here_kind(kernel_t* k, fn_entry* e, wasm_val* a, int n_args,
                         wasm_val* result, kernel_prep_fn prep, void* pu, int me,
                         module_entry* from, module_entry* m);

static int run_here(kernel_t* k, fn_entry* e, const wasm_val* args, int n_args,
                    wasm_val* result, kernel_prep_fn prep, void* pu, int me,
                    module_entry* from) {
    wasm_val a[K_MAX_ARGS];
    if (n_args > 0) memcpy(a, args, sizeof(wasm_val) * (size_t)n_args);
    if (prep) prep(pu, a, n_args);
    module_entry* m = e->mod;
    /* Every call run here counts, a host service's too (a host_plan_run
     * plan running itself nests through the services alone). */
    if (kstack_low() || gate_depth_enter(&g_depth[me], (void**)g_path[me], e) != 0) {
        static int said;
        if (said++ < 8)
            printf("[kernel] %s.%s refused: calls nested %d deep%s\n",
                   m->name, e->name, g_depth[me],
                   g_depth[me] >= K_MAX_DEPTH ? "" : ", stack nearly full");
        return K_ERR_TOO_DEEP;
    }
    if (g_depth[me] > g_depth_max) {
        g_depth_max = g_depth[me];
        if (g_depth_max > 8) printf("[kernel] calls nested %d deep (deepest so far)\n", g_depth_max);
    }
    int rc = run_here_kind(k, e, a, n_args, result, prep, pu, me, from, m);
    gate_depth_leave(&g_depth[me]);
    return rc;
}

/* The calls in progress, every core that has any, outermost first:
 * "core 0: desktop.desktop_tick > agentdo.agent_run > host_x.host_y".
 * Reads only (safe from a crash handler); out always ends with 0. */
int kernel_call_path(char* out, int max) {
    int n = 0;
    if (!out || max <= 0) return 0;
    out[0] = 0;
    for (int c = 0; c < K_MAX_CORES; c++) {
        int d = g_depth[c];
        if (d <= 0) continue;
        if (d > K_MAX_DEPTH) d = K_MAX_DEPTH;
        n += snprintf(out + n, (size_t)(max - n), "%score %d: ", n ? "; " : "", c);
        if (n >= max) { out[max - 1] = 0; return max - 1; }
        for (int i = 0; i < d; i++) {
            fn_entry* e = g_path[c][i];
            n += snprintf(out + n, (size_t)(max - n), "%s%s.%s", i ? " > " : "",
                          e && e->mod ? e->mod->name : "?", e ? e->name : "?");
            if (n >= max) { out[max - 1] = 0; return max - 1; }
        }
    }
    return n;
}

static int run_here_kind(kernel_t* k, fn_entry* e, wasm_val* a, int n_args,
                         wasm_val* result, kernel_prep_fn prep, void* pu, int me,
                         module_entry* from, module_entry* m) {
    switch (m->kind) {
        case MODULE_APP: {
            if (!k->wasm_invoker) {
                kernel_set_last_error("no wasm invoker installed");
                return K_ERR_INTERNAL;
            }

            void* handle = m->handle;
            uint32_t idx = e->wasm_index;
            m->busy++;
            module_entry* prev = g_cur[me];
            module_entry* prev_from = g_from[me];
            g_from[me] = from;
            acct_switch(me, m);
            int depth = klock_drop(me);
            int rc = k->wasm_invoker(k->wasm_runtime_ctx, handle, idx,
                                     a, n_args, result);
            klock_take(me, depth);
            g_from[me] = prev_from;
            /* A call that stopped (a trap, out of its instruction budget):
             * counted, and something a watching module may look at. */
            if (rc != K_OK) { m->n_fault++; g_kevents++; }
            /* The step again, after the call and still on this core, to
             * copy what the callee wrote for its caller (out buffers). */
            if (prep) prep(pu, NULL, -1);
            acct_switch(me, prev);
            m->busy--;
            return rc;
        }
        case MODULE_DRIVER_INPROC:
        case MODULE_DRIVER_OOP:
            /* An OOP supervisor registers a stub native_fn that does the
             * marshalling, so both dispatch as native. */
            if (!e->fn_ptr) return K_ERR_INTERNAL;
            return e->fn_ptr(e->user, a, n_args, result);
    }
    return K_ERR_INTERNAL;
}

/* Run a request taken from this core's queue. */
static void run_request(kreq* r, int me) {
    kernel_t* k = g_kernel;
    klock_acquire(me);
    module_entry* m = r->m;
    m->queued--;
    r->state = 2;
    void* old_ctx = g_ctx[me];
    module_entry* old_posted = g_posted[me];
    g_ctx[me] = r->ctx;
    g_posted[me] = r->posted;
    int rc;
    fn_entry* e = (k && m->live) ? hash_lookup(k, m->name, r->fn) : NULL;
    if (!e || e->mod != m) rc = K_ERR_NO_SUCH_FN;
    else if ((rc = check_call(e, r->n_args)) == K_OK) {
        if (r->is_post && k->post_cb) k->post_cb(m->name, 0);
        rc = run_here(k, e, r->args, r->n_args, r->want_result ? &r->res : NULL,
                      r->prep, r->prep_user, me, r->from);
        if (r->is_post && k->post_cb) k->post_cb(m->name, 1);
    }
    g_ctx[me] = old_ctx;
    g_posted[me] = old_posted;
    r->rc = rc;
    if (r->is_post && rc != K_OK) {
        if (!m->post_rc)
            printf("[cpu] %s.%s on core %d: %s\n", m->name, r->fn, me, kernel_strerror(rc));
        m->post_rc = rc;
    }
    /* After this store a synchronous request's caller may return: r is
     * not touched again. */
    __atomic_store_n(&r->state, r->is_post ? 0 : 3, __ATOMIC_RELEASE);
    klock_release();
    cpu_sev();
}

static int service_one(int me) {
    kreq* r = qpop(me);
    if (!r) return 0;
    run_request(r, me);
    return 1;
}

int kernel_service(void) {
    int me = core_id(), n = 0;
    if (!g_kernel_smp || !g_kernel) return 0;
    while (service_one(me)) n++;
    return n;
}

void kernel_secondary_main(int core) {
    while (!g_kernel) cpu_wfe();
    for (;;) if (!service_one(core)) cpu_wfe();
}

/* Wait (with the lock let go) until *state leaves the values below
 * `until`, running this core's own queue meanwhile. */
static void wait_for(volatile int* state, int done, int me) {
    module_entry* prev = g_cur[me];
    acct_switch(me, NULL);
    while (__atomic_load_n(state, __ATOMIC_ACQUIRE) != done)
        if (!service_one(me)) cpu_wfe();
    acct_switch(me, prev);
}

/* Hand the call to `target` and wait for it. Lock held on entry/exit. */
static int run_remote(module_entry* m, const char* fn,
                      const wasm_val* args, int n_args, wasm_val* result,
                      kernel_prep_fn prep, void* pu, int target, int me) {
    kreq r;
    memset(&r, 0, sizeof r);
    r.m = m;
    strncpy(r.fn, fn, sizeof r.fn - 1);
    if (n_args > 0) memcpy(r.args, args, sizeof(wasm_val) * (size_t)n_args);
    r.n_args = n_args;
    r.want_result = result != NULL;
    r.prep = prep;
    r.prep_user = pu;
    r.ctx = g_ctx[me];
    r.posted = g_posted[me];
    r.from = g_cur[me];
    r.state = 1;
    m->queued++;
    if (!qpush(target, &r)) { m->queued--; return K_ERR_INTERNAL; }
    int depth = klock_drop(me);
    cpu_sev();
    wait_for(&r.state, 3, me);
    klock_take(me, depth);
    if (result && r.rc == K_OK) *result = r.res;
    return r.rc;
}

int kernel_call_prep(kernel_t* k,
                     const char* module, const char* fn,
                     const wasm_val* args, int n_args,
                     wasm_val* result,
                     kernel_prep_fn prep, void* prep_user) {
    if (!k || !module || !fn) return K_ERR_BAD_ARGS;
    if (n_args < 0 || n_args > K_MAX_ARGS) return K_ERR_BAD_ARGS;
    int me = core_id();
    klock_acquire(me);
    int rc;
    fn_entry* e = hash_lookup(k, module, fn);
    /* a function the caller's domain cannot see does not exist for it */
    if (e && !fn_visible(k, e, me)) e = NULL;
    if (!e) rc = K_ERR_NO_SUCH_FN;
    else if ((rc = check_call(e, n_args)) == K_OK &&
             (rc = account(e, me)) == K_OK) {
        module_entry* m = e->mod;
        int target = m->core;
        /* Inside a posted call, services run right here (drawing then
         * records instead of drawing; see host_draw). */
        if (m->kind != MODULE_APP && g_posted[me]) target = -1;
        if (!g_kernel_smp || target < 0 || target == me)
            rc = run_here(k, e, args, n_args, result, prep, prep_user, me, g_cur[me]);
        else
            rc = run_remote(m, fn, args, n_args, result, prep, prep_user, target, me);
    }
    klock_release();
    return rc;
}

int kernel_call(kernel_t* k,
                const char* module, const char* fn,
                const wasm_val* args, int n_args,
                wasm_val* result) {
    return kernel_call_prep(k, module, fn, args, n_args, result, NULL, NULL);
}

/* A call whose result the caller does not need. If the module runs on
 * another core the call is queued there and this returns at once (after
 * waiting at most wait_ms for it, if the module had nothing else to do);
 * a queued, not yet started call of the same function is updated instead
 * of queued again. On the same core it is an ordinary call. */
int kernel_post(kernel_t* k, const char* module, const char* fn,
                const wasm_val* args, int n_args, int wait_ms) {
    if (!k || !module || !fn) return K_ERR_BAD_ARGS;
    if (n_args < 0 || n_args > K_MAX_ARGS) return K_ERR_BAD_ARGS;
    int me = core_id();
    klock_acquire(me);
    fn_entry* e = hash_lookup(k, module, fn);
    if (e && !fn_visible(k, e, me)) e = NULL;
    int rc = e ? check_call(e, n_args) : K_ERR_NO_SUCH_FN;
    if (rc != K_OK) { klock_release(); return rc; }
    module_entry* m = e->mod;
    if (!g_kernel_smp || m->kind != MODULE_APP || m->core == me || g_posted[me]) {
        klock_release();
        return kernel_call(k, module, fn, args, n_args, NULL);
    }
    if (m->post_rc) {                    /* report a posted call that failed */
        rc = m->post_rc;
        m->post_rc = 0;
        klock_release();
        return rc;
    }
    if ((rc = account(e, me)) != K_OK) { klock_release(); return rc; }
    int was_idle = module_idle(m);
    kreq* slot = NULL;
    for (int i = 0; i < K_POSTS && !slot; i++)
        if (m->post[i].state == 1 && !strcmp(m->post[i].fn, fn)) {
            slot = &m->post[i];
            if (n_args > 0) memcpy(slot->args, args, sizeof(wasm_val) * (size_t)n_args);
        }
    for (int i = 0; i < K_POSTS && !slot; i++)
        if (m->post[i].state == 0) {
            kreq* r = &m->post[i];
            memset(r, 0, sizeof *r);
            r->m = m;
            strncpy(r->fn, fn, sizeof r->fn - 1);
            if (n_args > 0) memcpy(r->args, args, sizeof(wasm_val) * (size_t)n_args);
            r->n_args = n_args;
            r->posted = m;
            r->is_post = 1;
            r->ctx = NULL;
            r->from = g_cur[me];
            r->state = 1;
            m->queued++;
            if (!qpush(m->core, r)) { m->queued--; r->state = 0; rc = K_ERR_INTERNAL; }
            else slot = r;
        }
    /* No free slot: the call is dropped; the module is far behind. */
    cpu_sev();
    if (slot && was_idle && wait_ms > 0) {
        uint64_t end = now_ticks() + tick_hz() / 1000 * (uint64_t)wait_ms;
        int depth = klock_drop(me);
        module_entry* prev = g_cur[me];
        acct_switch(me, NULL);
        while (!module_idle(m) && now_ticks() < end)
            if (!service_one(me)) cpu_wfe();
        acct_switch(me, prev);
        klock_take(me, depth);
    }
    klock_release();
    return rc;
}

/* ─── Placement ───────────────────────────────────────────────────────── */

static int map_core(int n) { return g_core_ids[(n < 0 ? 0 : n) % g_ncores]; }

int kernel_place(kernel_t* k, const char* name, int core_hint, int heavy_hint) {
    if (!k || !name) return K_ERR_BAD_ARGS;
    klock_acquire(core_id());
    module_entry* m = find_module(k, name);
    if (!m) { klock_release(); return K_ERR_NO_SUCH_MODULE; }
    m->hint_heavy = heavy_hint ? 1 : 0;
    if (core_hint >= 0) {
        m->hint_core = core_hint;
        if (!m->pinned && module_idle(m)) m->core = map_core(core_hint);
        printf("[cpu] %s asked for core %d, starts on core %d\n", name, core_hint, m->core);
    }
    k->bal_dirty = 1;
    klock_release();
    return K_OK;
}

int kernel_pin(kernel_t* k, const char* name, int core) {
    if (!k || !name) return K_ERR_BAD_ARGS;
    klock_acquire(core_id());
    module_entry* m = find_module(k, name);
    if (m) { m->pinned = 1; m->core = map_core(core); }
    klock_release();
    return m ? K_OK : K_ERR_NO_SUCH_MODULE;
}

int kernel_module_core(kernel_t* k, const char* name) {
    if (!k || !name) return -1;
    klock_acquire(core_id());
    module_entry* m = find_module(k, name);
    int c = m ? m->core : -1;
    klock_release();
    return c;
}

/* Log the placement when it changed. */
static void balance_log(kernel_t* k) {
    uint32_t sig = 2166136261u;
    for (int i = 0; i < k->n_mods; i++) {
        module_entry* m = k->mods[i];
        if (m->kind != MODULE_APP) continue;
        sig = (sig ^ (uint32_t)(uintptr_t)m) * 16777619u;
        sig = (sig ^ (uint32_t)(m->core * 2 + m->heavy)) * 16777619u;
    }
    if (sig == k->bal_sig) return;
    k->bal_sig = sig;
    for (int i = 0; i < k->n_mods; i++) {
        module_entry* m = k->mods[i];
        if (m->kind != MODULE_APP || !m->heavy) continue;
        int alone = 1;
        for (int j = 0; j < k->n_mods; j++)
            if (k->mods[j] != m && k->mods[j]->kind == MODULE_APP && k->mods[j]->core == m->core)
                alone = 0;
        if (m->hint_heavy && m->load <= K_HEAVY_PCT)
            printf("[cpu] %s: heavy (hint), core %d%s\n", m->name, m->core, alone ? " (alone)" : "");
        else
            printf("[cpu] %s: heavy (%d%%), core %d%s\n", m->name, m->load, m->core, alone ? " (alone)" : "");
    }
    for (int i = 0; i < k->n_mods; i++)
        if (k->mods[i]->kind == MODULE_APP && k->mods[i]->pinned)
            printf("[cpu] %s: kept on core %d\n", k->mods[i]->name, k->mods[i]->core);
    for (int c = 0; c < g_ncores; c++) {
        int core = g_core_ids[c], n = 0, len = 0;
        char line[512];
        line[0] = 0;
        for (int i = 0; i < k->n_mods; i++) {
            module_entry* m = k->mods[i];
            if (m->kind != MODULE_APP || m->heavy || m->pinned || m->core != core) continue;
            n++;
            int l = (int)strlen(m->name);
            if (len + l + 2 < (int)sizeof line - 16) {
                line[len++] = ' ';
                memcpy(line + len, m->name, (size_t)l);
                len += l;
                line[len] = 0;
            } else if (len < (int)sizeof line - 6 && line[len - 1] != '.') {
                memcpy(line + len, " ...", 5);
                len += 4;
            }
        }
        if (n) printf("[cpu] light modules on core %d (%d):%s\n", core, n, line);
    }
}

void kernel_balance(kernel_t* k) {
    if (!k || g_ncores < 2) return;
    uint64_t t = now_ticks(), hz = tick_hz();
    /* Due every K_BALANCE_MS, but only if a module ran meanwhile: an idle
     * system is not looked over at all. */
    int due = hz && t - k->bal_t >= hz / 1000 * K_BALANCE_MS && g_bal_ran;
    if (!due && !k->bal_dirty) return;
    klock_acquire(core_id());
    if (grow((void**)&k->bal_want, &k->bal_cap, k->n_mods, K_MODS_START, K_MAX_MODULES, sizeof(int)) ||
        grow((void**)&k->bal_of, &k->bal_cap2, k->n_mods, K_MODS_START, K_MAX_MODULES, sizeof(module_entry*))) {
        klock_release();
        return;                                   /* tried again next time */
    }
    if (due) g_bal_ran = 0;
    if (due) {
        uint64_t dt = t - k->bal_t;
        for (int i = 0; i < k->n_mods; i++) {
            module_entry* m = k->mods[i];
            uint64_t used = m->ticks - m->ticks_seen;
            m->ticks_seen = m->ticks;
            m->load = dt ? (int)(used * 100 / dt) : 0;
        }
        k->bal_t = t;
    }
    k->bal_dirty = 0;

    /* Classify. */
    for (int i = 0; i < k->n_mods; i++) {
        module_entry* m = k->mods[i];
        if (m->kind != MODULE_APP || m->pinned) { m->heavy = 0; continue; }
        m->heavy = m->hint_heavy || m->load > K_HEAVY_PCT ||
                   (m->heavy && m->load > K_HEAVY_PCT / 2);
    }

    /* Heavy modules get a spare core each (cores other than 0): first
     * those already alone on one, then the rest, busiest first. A heavy
     * module with no spare core left is placed like a light one. */
    module_entry* owner[K_MAX_CORES] = { 0 };
    module_entry** want_core_of = k->bal_of;
    int* want = k->bal_want;
    for (int i = 0; i < k->n_mods; i++) want[i] = -1, want_core_of[i] = k->mods[i];
    for (int i = 0; i < k->n_mods; i++) {
        module_entry* m = k->mods[i];
        if (!m->heavy) continue;
        for (int c = 1; c < g_ncores; c++)
            if (m->core == g_core_ids[c] && !owner[c]) { owner[c] = m; want[i] = m->core; break; }
    }
    for (;;) {
        int best = -1;
        for (int i = 0; i < k->n_mods; i++) {
            module_entry* m = k->mods[i];
            if (!m->heavy || want[i] >= 0) continue;
            if (best < 0 || m->load > k->mods[best]->load) best = i;
        }
        if (best < 0) break;
        int c = 1;
        while (c < g_ncores && owner[c]) c++;
        if (c >= g_ncores) break;
        owner[c] = k->mods[best];
        want[best] = g_core_ids[c];
    }

    /* Light modules share the spare cores no heavy module took, or core 0
     * if there are none. A module stays where it is if that is one of
     * them, goes to its `core:` hint if that is one, or else to the one
     * with the fewest modules. */
    int light[K_MAX_CORES], n_light = 0, count[K_MAX_CORES] = { 0 };
    for (int c = 1; c < g_ncores; c++) if (!owner[c]) light[n_light++] = g_core_ids[c];
    if (!n_light) light[n_light++] = g_core_ids[0];
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < k->n_mods; i++) {
            module_entry* m = k->mods[i];
            if (m->kind != MODULE_APP || m->pinned || want[i] >= 0) continue;
            int pick = -1;
            for (int j = 0; j < n_light; j++) if (light[j] == m->core) pick = j;
            if (pass == 0) {
                if (pick >= 0) { want[i] = m->core; count[pick]++; }
                continue;
            }
            if (m->hint_core >= 0)
                for (int j = 0; j < n_light; j++) if (light[j] == map_core(m->hint_core)) pick = j;
            if (pick < 0) {
                pick = 0;
                for (int j = 1; j < n_light; j++) if (count[j] < count[pick]) pick = j;
            }
            want[i] = light[pick];
            count[pick]++;
        }
    }

    /* Move what is idle; the rest is tried again on the next pass. */
    for (int i = 0; i < k->n_mods; i++) {
        module_entry* m = want_core_of[i];
        if (want[i] < 0 || want[i] == m->core) continue;
        if (!module_idle(m)) { k->bal_dirty = 1; continue; }
        m->core = want[i];
    }
    balance_log(k);
    klock_release();
}

/* ─── Health ──────────────────────────────────────────────────────────── */

void kernel_mark_degraded(kernel_t* k, const char* name, const char* reason) {
    if (!k || !name) return;
    klock_acquire(core_id());
    module_entry* m = find_module(k, name);
    if (m && m->state != MS_DEAD) {
        m->state = MS_DEGRADED;
        fire(k, KEV_DEGRADED, name, reason);
    }
    klock_release();
}

void kernel_mark_dead(kernel_t* k, const char* name, const char* reason) {
    if (!k || !name) return;
    klock_acquire(core_id());
    module_entry* m = find_module(k, name);
    if (m) {
        m->state = MS_DEAD;
        fire(k, KEV_DEAD, name, reason);
    }
    klock_release();
}

module_state kernel_get_state(kernel_t* k, const char* name) {
    if (!k || !name) return MS_DEAD;
    klock_acquire(core_id());
    module_entry* m = find_module(k, name);
    module_state s = m ? m->state : MS_DEAD;
    klock_release();
    return s;
}

/* ─── Calls by function name ──────────────────────────────────────────── */

int kernel_provider(kernel_t* k, const char* fn, char* mod, size_t max) {
    if (!k || !fn) return 0;
    int me = core_id();
    klock_acquire(me);
    uint32_t d = caller_domain(k, me);
    int n = 0;
    /* first the caller's own domain; then, for the system, every
     * domain, and for any other domain what was shared with it */
    fn_entry* first = NULL;   /* the earliest registered, as before */
    for (int pass = 0; pass < 2 && n == 0; pass++) {
        for (fn_entry* e = k->nhash[hash_str(fn) & (k->hash_size - 1)]; e; e = e->name_next) {
            if (strcmp(e->name, fn) != 0) continue;
            if (pass == 0 ? e->mod->domain != d : !fn_visible(k, e, me)) continue;
            /* The system finds another domain's function by name only
             * under that module's own name (<module>_...: an app the
             * desktop runs). Any other name a fenced module exports is
             * not the system's to find: else it answered the system's
             * calls whenever no system module had that name (it caught
             * the agent's API key while claudeapi was out). */
            if (pass == 1 && d == k->sys_dom && e->mod->domain != k->sys_dom &&
                !gate_named_for(e->name, e->mod->name)) continue;
            n++;
            if (!first || e->seq < first->seq) first = e;
        }
    }
    if (first && mod && max) {
        strncpy(mod, first->module, max - 1);
        mod[max - 1] = 0;
    }
    klock_release();
    return n;
}

/* splitmix32: spreads a number's bits over all 32 */
static uint32_t mix32(uint32_t x) {
    x += 0x9E3779B9u;
    x = (x ^ (x >> 16)) * 0x85EBCA6Bu;
    x = (x ^ (x >> 13)) * 0xC2B2AE35u;
    return x ^ (x >> 16);
}

/* a number for a new domain: not 0, the system's, NONE, ALL or in use.
 * Kernel lock held. */
static int domain_used(void* ctx, uint32_t d) {
    kernel_t* k = (kernel_t*)ctx;
    for (int i = 0; i < k->n_mods; i++) if (k->mods[i]->domain == d) return 1;
    /* a number still in a share list (its modules gone) is not new: a
     * module given it would start with what was shared (found by CBMC,
     * tests/cbmc/gate.c rule R) */
    for (int i = 0; i < k->n_fns; i++)
        for (int j = 0; j < k->fns[i]->n_share; j++) if (k->fns[i]->share[j] == d) return 1;
    return 0;
}
static uint32_t pick_domain(kernel_t* k) {
    uint64_t t = now_ticks();
    for (;;) {
        uint32_t d = mix32(k->dom_seed ^ (uint32_t)t ^ (uint32_t)(t >> 32) ^
                           (++k->dom_count * 0x9E3779B9u));
        if (gate_domain_fresh(d, k->sys_dom, domain_used, k)) return d;
    }
}

uint32_t kernel_system_domain(kernel_t* k) { return k ? k->sys_dom : K_DOMAIN_NONE; }

uint32_t kernel_new_domain(kernel_t* k) {
    if (!k) return 0;
    int me = core_id();
    klock_acquire(me);
    uint32_t d = caller_domain(k, me) == k->sys_dom ? pick_domain(k) : 0;
    klock_release();
    return d;
}

void kernel_domain_seed(kernel_t* k, uint32_t seed) {
    if (!k) return;
    klock_acquire(core_id());
    k->dom_seed = mix32(k->dom_seed ^ seed);
    /* nothing registered yet: the system's number made anew from it */
    if (k->n_mods == 0 && k->n_gone == 0) {
        k->sys_dom = 0;
        k->sys_dom = pick_domain(k);
    }
    klock_release();
}

/* 1 if the code calling now runs in the system's domain (C code does) */
int kernel_caller_is_system(kernel_t* k) {
    if (!k) return 0;
    return caller_domain(k, core_id()) == k->sys_dom;
}

int kernel_set_domain(kernel_t* k, const char* module, uint32_t domain) {
    if (!k || !module || domain == K_DOMAIN_NONE || domain == K_DOMAIN_ALL) return K_ERR_BAD_ARGS;
    int me = core_id();
    klock_acquire(me);
    int rc = K_OK;
    module_entry* m = find_module(k, module);
    if (caller_domain(k, me) != k->sys_dom) rc = K_ERR_REFUSED;
    else if (!m) rc = K_ERR_NO_SUCH_MODULE;
    else { m->domain = domain; k->gen++; }
    klock_release();
    return rc;
}

uint32_t kernel_domain(kernel_t* k, const char* module) {
    if (!k || !module) return K_DOMAIN_NONE;
    klock_acquire(core_id());
    module_entry* m = find_module(k, module);
    uint32_t d = m ? m->domain : K_DOMAIN_NONE;
    klock_release();
    return d;
}

int kernel_share(kernel_t* k, const char* module, const char* fn, uint32_t domain) {
    if (!k || !module || !fn || domain == K_DOMAIN_NOBODY) return K_ERR_BAD_ARGS;
    int me = core_id();
    klock_acquire(me);
    int rc = K_OK;
    fn_entry* e = hash_lookup(k, module, fn);
    if (caller_domain(k, me) != k->sys_dom) rc = K_ERR_REFUSED;
    else if (!e) rc = K_ERR_NO_SUCH_FN;
    else rc = gate_share(1, e->mod->domain == k->sys_dom, &e->share_all,
                         &e->n_share, e->share, domain);
    if (rc == K_OK) k->gen++;
    klock_release();
    return rc;
}

uint32_t kernel_generation(kernel_t* k) { return k ? k->gen : 0; }

/* Changes when a module registers or leaves, a call is refused, or a
 * clamp changes: something worth looking at. */
uint32_t kernel_events(kernel_t* k) { return k ? k->gen + g_kevents : 0; }

/* ─── Introspection ───────────────────────────────────────────────────── */

int kernel_list_modules(kernel_t* k, module_info* out, int* count) {
    if (!k || !count) return K_ERR_BAD_ARGS;
    klock_acquire(core_id());
    int cap = *count, rc = K_OK;
    *count = k->n_mods;
    if (cap < k->n_mods || !out) rc = K_ERR_BAD_ARGS;
    else for (int i = 0; i < k->n_mods; i++) {
        out[i].name        = k->mods[i]->name;
        out[i].kind        = k->mods[i]->kind;
        out[i].state       = k->mods[i]->state;
        out[i].n_functions = k->mods[i]->n_functions;
    }
    klock_release();
    return rc;
}

int kernel_list_functions(kernel_t* k, const char* module,
                          fn_info* out, int* count) {
    if (!k || !module || !count) return K_ERR_BAD_ARGS;
    klock_acquire(core_id());
    module_entry* m = find_module(k, module);
    if (!m) { *count = 0; klock_release(); return K_ERR_NO_SUCH_MODULE; }

    int cap = *count;
    int n = 0;
    for (int i = 0; i < k->n_fns; i++) {
        if (k->fns[i]->mod == m) {
            if (out && n < cap) {
                out[n].name     = k->fns[i]->name;
                out[n].n_params = k->fns[i]->n_params;
                out[n].ret      = k->fns[i]->ret;
            }
            n++;
        }
    }
    *count = n;
    klock_release();
    if (cap < n) return K_ERR_BAD_ARGS;
    return K_OK;
}

/* ─── Counting and clamps: reading and setting ───────────────────────── */

int kernel_stat(kernel_t* k, int index, int what) {
    if (!k) return -1;
    if (index < 0)                       /* the cores: the what-th one's id */
        return what >= 0 && what < g_ncores ? g_core_ids[what] : -1;
    klock_acquire(core_id());
    int v = -1;
    if (index < k->n_mods) {
        module_entry* m = k->mods[index];
        uint32_t s = k_sec();
        switch (what) {
            case KS_OUT:      v = (int)m->n_out; break;
            case KS_IN:       v = (int)m->n_in; break;
            case KS_OUT_RATE: v = rate_avg(&m->r_out, s); break;
            case KS_REACH:    v = m->reach_n; break;
            case KS_FOREIGN:  v = (int)m->n_foreign; break;
            case KS_REFUSED:  v = (int)m->n_refused; break;
            case KS_CLAMP:    v = m->cl.level; break;
            case KS_BUDGET:   v = m->cl.budget; break;
            case KS_CORE:     v = m->core; break;
            case KS_LOAD:     v = m->load; break;
            case KS_HEAVY:    v = m->heavy + 2 * m->pinned; break;
            case KS_IN_RATE:  v = rate_avg(&m->r_in, s); break;
            case KS_KIND:     v = m->kind; break;
            case KS_NOW:      rate_roll(&m->r_out, s); v = (int)m->r_out.n[s % K_RATE]; break;
            case KS_AGE:      v = (int)(s - m->born); break;
            case KS_ALLOW:    v = m->cl.n_allow; break;
            case KS_ID:       v = m->id; break;
            case KS_BORN:     v = (int)m->born; break;
            case KS_FAULT:    v = (int)m->n_fault; break;
        }
    }
    klock_release();
    return v;
}

int kernel_stat_top(kernel_t* k, int index, int i, char* name, size_t max) {
    if (!k || i < 0 || i >= K_TOP) return -1;
    klock_acquire(core_id());
    int v = -1;
    if (index >= 0 && index < k->n_mods) {
        /* the i-th by count, most first */
        module_entry* m = k->mods[index];
        int used[K_TOP] = { 0 }, pick = -1;
        for (int r = 0; r <= i; r++) {
            pick = -1;
            for (int j = 0; j < K_TOP; j++)
                if (!used[j] && m->top[j].n && (pick < 0 || m->top[j].n > m->top[pick].n))
                    pick = j;
            if (pick < 0) break;
            used[pick] = 1;
        }
        if (pick >= 0) {
            v = (int)m->top[pick].n;
            if (name && max) snprintf(name, max, "%s", m->top[pick].name);
        }
    }
    klock_release();
    return v;
}

/* The name of the module that called the one running on this core
 * (none: the boot loop, or a host service). 0, or -1 if none. */
int kernel_caller(kernel_t* k, char* name, size_t max) {
    if (!k || !name || !max) return -1;
    int me = core_id();
    klock_acquire(me);
    module_entry* f = g_from[me];
    int rc = -1;
    if (f && f->name) { snprintf(name, max, "%s", f->name); rc = 0; }
    klock_release();
    return rc;
}

int kernel_module_index(kernel_t* k, const char* name) {
    if (!k || !name) return -1;
    klock_acquire(core_id());
    int v = -1;
    for (int i = 0; i < k->n_mods; i++)
        if (strcmp(k->mods[i]->name, name) == 0) { v = i; break; }
    klock_release();
    return v;
}

/* The clamp `name` names: a module's, or "*" the one new modules get.
 * NULL (and *rc set) if there is none, or if the module running on this
 * core is clamped: a clamped module changes no clamp. */
static kclamp* clamp_of(kernel_t* k, const char* name, int me, int* rc) {
    module_entry* c = g_cur[me];
    if (c && c->cl.level) {
        refuse(c, fnv("clamp"), "changing a clamp", "");
        *rc = K_ERR_REFUSED;
        return NULL;
    }
    if (!strcmp(name, "*")) return &k->new_cl;
    module_entry* m = find_module(k, name);
    if (!m) *rc = K_ERR_NO_SUCH_MODULE;
    return m ? &m->cl : NULL;
}

int kernel_clamp(kernel_t* k, const char* name, int level, int budget) {
    if (!k || !name || level < K_CLAMP_OPEN || level > K_CLAMP_HARD) return K_ERR_BAD_ARGS;
    int me = core_id(), rc = K_OK;
    if (budget < 0) budget = 0;
    klock_acquire(me);
    kclamp* c = clamp_of(k, name, me, &rc);
    if (c && (c->level != level || c->budget != budget)) {
        if (budget) printf("[clamp] %s: %s, %d calls/s\n", name, g_level_name[level], budget);
        else        printf("[clamp] %s: %s\n", name, g_level_name[level]);
        c->level = level;
        g_kevents++;
        c->budget = budget;
    }
    klock_release();
    return rc;
}

int kernel_clamp_allow(kernel_t* k, const char* name, const char* fn) {
    if (!k || !name || !fn) return K_ERR_BAD_ARGS;
    int me = core_id(), rc = K_OK;
    klock_acquire(me);
    kclamp* c = clamp_of(k, name, me, &rc);
    if (c && !fn[0]) c->n_allow = 0;                 /* "" clears the list */
    else if (c) {
        int dup = 0;
        for (int i = 0; i < c->n_allow; i++) if (!strcmp(c->allow[i], fn)) dup = 1;
        if (!dup) {
            if (!c->allow) c->allow = malloc(sizeof(*c->allow) * K_ALLOW);
            if (!c->allow || c->n_allow >= K_ALLOW) rc = K_ERR_OOM;
            else snprintf(c->allow[c->n_allow++], K_FNAME, "%s", fn);
        }
    }
    klock_release();
    return rc;
}

int kernel_set_relay(kernel_t* k, const char* name) {
    if (!k || !name) return K_ERR_BAD_ARGS;
    klock_acquire(core_id());
    module_entry* m = find_module(k, name);
    if (m) m->relay = 1;
    klock_release();
    return m ? K_OK : K_ERR_NO_SUCH_MODULE;
}

int kernel_mark_writes(kernel_t* k, const char* module, const char* fn) {
    if (!k || !module || !fn) return K_ERR_BAD_ARGS;
    klock_acquire(core_id());
    fn_entry* e = hash_lookup(k, module, fn);
    if (e) e->writes = 1;
    klock_release();
    return e ? K_OK : K_ERR_NO_SUCH_FN;
}

int kernel_write_check(kernel_t* k, const char* target, int changed) {
    if (!k || !target) return K_OK;
    int me = core_id(), rc = K_OK;
    klock_acquire(me);
    module_entry* c = g_cur[me];
    if (c && strcmp(c->name, target) != 0) {
        /* a domain is where changes stop: outside the system, a module
         * may change only modules of its own domain (their footer, their
         * data blocks, their file); never across into another layer */
        module_entry* t = find_module(k, target);
#ifdef NEOS_DOMAINS_OFF
        if (0) {
#else
        if (c->domain != k->sys_dom && (!t || t->domain != c->domain)) {
#endif
            char what[80];
            snprintf(what, sizeof what, "a change to %s, another domain,", target);
            refuse(c, fnv(what), what, "domain");
            rc = K_ERR_REFUSED;
        } else if (c->cl.level >= K_CLAMP_OWN) {
            char what[80];
            snprintf(what, sizeof what, "a change to %s", target);
            refuse(c, fnv(what), what, "");
            rc = K_ERR_REFUSED;
        } else if (changed) c->n_foreign++;
    }
    klock_release();
    return rc;
}
