/* host_plan.c — the cortex service: plan executor, name hashes, weights.
 *
 * Modules talk only through the kernel. A module that wants a sequence
 * of calls made (the cortex, running a program) writes a "plan" in its
 * own memory and submits it with host_plan_run; this service makes each
 * call through the kernel (kernel_call_prep), so the callee may be any
 * module on any core, and host services too.
 *
 * Plan format (i32 words, little-endian):
 *
 *   op 1  CALL         [1][fn_hash][argc][args...]
 *   op 2  CALL_IF      [2][value][fn_hash][argc][args...]
 *                      made only if the last result equals value
 *   op 3  LOAD_RESULT  [3][value]       the last result becomes value
 *   op 4  SET_WEIGHT   [4][src_hash][dst_hash][weight]
 *   op 5  ARGS         [5][result_mask][string_mask]
 *                      modifies the next CALL / CALL_IF: argument i is
 *                      replaced by the last result if bit i of
 *                      result_mask is set; it is the address (in the
 *                      plan's module) of a NUL-terminated string, copied
 *                      into the callee's memory, if bit i of string_mask
 *                      is set
 *
 * A call names only the function (the hash of its name): the module that
 * provides it is found through the kernel registry when the plan runs.
 * No plan names a module.
 *
 * Ops 1-4 are steps, counted from 0; op 5 is not. A call to a function
 * that returns nothing leaves the last result as it was. A step that
 * cannot be made (no function of that name, more than one module
 * providing it, wrong number of arguments, a trap) sets the last result
 * to -1 and the plan goes on. After a run, host_plan_step(i, what) tells
 * about step i:
 *   what 0  its result (the last result after it)
 *   what 1  its state: 1 called, value returned; 2 called, no value;
 *           3 a set or weight step; 0 skipped (CALL_IF not taken);
 *           -1 more than one module provides the function; -2 no such
 *           function; -3 wrong number of arguments; -4 the call failed
 *           (trap or kernel error)
 *   what 2  the parameter count of the function it named, or -1
 *
 * Names are FNV-32 hashes (host_hash_name).
 *
 * Weights: host_weight_set(src, dst, w) / host_weight_get(src, dst) keep
 * a number for a pair of hashes (plan op 4 sets one too). They are
 * learned state and are kept in the file of the module that uses them
 * (the first module to set or read a weight; the cortex, which runs the
 * programs), in its own data block `weights`, one readable line per pair:
 *       SRC DST WEIGHT
 * SRC and DST are written as the module or function name the hash
 * belongs to, or as #xxxxxxxx (the hash in hex) when no registered name
 * has it. The block is read the first time a weight is used and
 * rewritten whenever a weight changes; the file is saved when the system
 * is idle, like any module's data.
 *
 * State is per core (a plan runs on its caller's core); the weight table
 * is shared and used under the kernel lock.
 */

#include "host_plan.h"
#include "kernel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static kernel_t*        g_k;
static host_plan_config g_cfg;

/* ─── FNV-32 ─────────────────────────────────────────────────────── */

uint32_t host_plan_hash(const char* s) {
    uint32_t h = 0x811c9dc5u;
    while (*s) { h ^= (uint8_t)(*s++); h *= 0x01000193u; }
    return h;
}

static uint32_t fnv32_buf(const uint8_t* buf, size_t n) {
    uint32_t h = 0x811c9dc5u;
    for (size_t i = 0; i < n; i++) { h ^= buf[i]; h *= 0x01000193u; }
    return h;
}

/* ─── Registry lookups (kernel lock held: the arrays are shared) ─── */

#define LK_MODS 1024
#define LK_FNS  4096
static module_info g_mods[LK_MODS];
static fn_info     g_fns[LK_FNS];

/* Find the function whose name hashes to fh, in whichever module
 * provides it; copy the module's and the function's names and its
 * signature. Returns how many functions have that hash (one is needed
 * for a call). */
static int find_function(uint32_t fh, char* mod, size_t mmax, char* out, size_t max,
                         int* n_params, int* returns) {
    int nm = LK_MODS, found = 0;
    kernel_lock();
    if (kernel_list_modules(g_k, g_mods, &nm) == K_OK) {
        for (int m = 0; m < nm; m++) {
            int n = LK_FNS;
            if (!g_mods[m].name || kernel_list_functions(g_k, g_mods[m].name, g_fns, &n) != K_OK)
                continue;
            for (int i = 0; i < n; i++)
                if (g_fns[i].name && host_plan_hash(g_fns[i].name) == fh) {
                    if (found++ == 0) {
                        snprintf(mod, mmax, "%s", g_mods[m].name);
                        snprintf(out, max, "%s", g_fns[i].name);
                        *n_params = g_fns[i].n_params;
                        *returns = g_fns[i].ret != WT_VOID;
                    }
                }
        }
    }
    kernel_unlock();
    return found;
}

/* A module or function name with this hash, for writing weights. */
static int name_of_hash(uint32_t h, char* out, size_t max) {
    int found = 0;
    kernel_lock();
    int nm = LK_MODS;
    if (kernel_list_modules(g_k, g_mods, &nm) == K_OK) {
        for (int i = 0; i < nm && !found; i++)
            if (g_mods[i].name && host_plan_hash(g_mods[i].name) == h) {
                snprintf(out, max, "%s", g_mods[i].name);
                found = 1;
            }
        for (int i = 0; i < nm && !found; i++) {
            int nf = LK_FNS;
            if (kernel_list_functions(g_k, g_mods[i].name, g_fns, &nf) != K_OK) continue;
            for (int f = 0; f < nf && !found; f++)
                if (g_fns[f].name && host_plan_hash(g_fns[f].name) == h) {
                    snprintf(out, max, "%s", g_fns[f].name);
                    found = 1;
                }
        }
    }
    kernel_unlock();
    return found;
}

/* ─── Weights ────────────────────────────────────────────────────── */

#define W_MAX 256
static struct { uint32_t src, dst; int32_t w; } g_w[W_MAX];
static int g_nw;
static int g_w_loaded;

static const char W_BLOCK[]  = "weights";
static char g_w_owner[64];      /* the module whose file keeps them */

static uint32_t parse_name(const char* s, size_t n) {
    if (n > 1 && s[0] == '#') {
        uint32_t v = 0;
        for (size_t i = 1; i < n; i++) {
            char c = s[i];
            int d = c >= '0' && c <= '9' ? c - '0' :
                    c >= 'a' && c <= 'f' ? c - 'a' + 10 :
                    c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (d < 0) break;
            v = (v << 4) | (uint32_t)d;
        }
        return v;
    }
    return fnv32_buf((const uint8_t*)s, n);
}

static char g_wtext[W_MAX * 112];

/* Read the `weights` block of the module that uses them (the caller),
 * once. */
static void weights_load(void) {
    if (g_w_loaded || !g_cfg.data_get || !g_cfg.caller) return;
    if (g_cfg.caller(g_w_owner, sizeof g_w_owner) != 0) return;   /* try later */
    int n = g_cfg.data_get(g_w_owner, W_BLOCK, g_wtext, (int)sizeof g_wtext - 1);
    if (n == -2) return;
    g_w_loaded = 1;
    if (n <= 0) return;
    g_wtext[n] = 0;
    const char* p = g_wtext;
    while (*p && g_nw < W_MAX) {
        const char* tok[3]; size_t len[3]; int nt = 0;
        while (*p && *p != '\n' && nt < 3) {
            while (*p == ' ' || *p == '\t') p++;
            if (!*p || *p == '\n') break;
            tok[nt] = p;
            while (*p && *p != ' ' && *p != '\t' && *p != '\n') p++;
            len[nt] = (size_t)(p - tok[nt]);
            nt++;
        }
        while (*p && *p != '\n') p++;
        if (*p) p++;
        if (nt < 3 || tok[0][0] == '/') continue;
        char num[16];
        size_t l = len[2] < sizeof num - 1 ? len[2] : sizeof num - 1;
        memcpy(num, tok[2], l); num[l] = 0;
        g_w[g_nw].src = parse_name(tok[0], len[0]);
        g_w[g_nw].dst = parse_name(tok[1], len[1]);
        g_w[g_nw].w = (int32_t)strtol(num, NULL, 10);
        g_nw++;
    }
}

static void weights_save(void) {
    if (!g_cfg.data_put || !g_w_loaded) return;
    int o = 0;
    for (int i = 0; i < g_nw; i++) {
        char a[64], b[64];
        if (!name_of_hash(g_w[i].src, a, sizeof a)) snprintf(a, sizeof a, "#%08x", (unsigned)g_w[i].src);
        if (!name_of_hash(g_w[i].dst, b, sizeof b)) snprintf(b, sizeof b, "#%08x", (unsigned)g_w[i].dst);
        o += snprintf(g_wtext + o, sizeof g_wtext - (size_t)o, "%s%s %s %d",
                      i ? "\n" : "", a, b, (int)g_w[i].w);
        if (o >= (int)sizeof g_wtext - 1) { o = (int)sizeof g_wtext - 1; break; }
    }
    g_cfg.data_put(g_w_owner, W_BLOCK, g_wtext, o);
}

static void weight_set(uint32_t src, uint32_t dst, int32_t w) {
    kernel_lock();
    weights_load();
    int i = 0;
    while (i < g_nw && !(g_w[i].src == src && g_w[i].dst == dst)) i++;
    if (i == g_nw) {
        if (g_nw >= W_MAX) { kernel_unlock(); printf("[cortex] weight table full\n"); return; }
        g_nw++;
        g_w[i].src = src; g_w[i].dst = dst; g_w[i].w = w + 1;   /* differs: saved */
    }
    if (g_w[i].w != w) {
        g_w[i].w = w;
        weights_save();
    }
    kernel_unlock();
}

static int32_t weight_get(uint32_t src, uint32_t dst) {
    int32_t w = 0;
    kernel_lock();
    weights_load();
    for (int i = 0; i < g_nw; i++)
        if (g_w[i].src == src && g_w[i].dst == dst) { w = g_w[i].w; break; }
    kernel_unlock();
    return w;
}

/* ─── Plan execution ─────────────────────────────────────────────── */

#define MAX_STEPS 64
#define MAX_ARGS  16
#define STR_MAX   256

typedef struct {
    int32_t last;                   /* the last result */
    int     n_steps;
    int32_t result[MAX_STEPS];
    int8_t  state[MAX_STEPS];
    int8_t  params[MAX_STEPS];
} plan_state;

static plan_state g_ps[K_MAX_CORES];

/* Strings of one call: read from the plan's module on its core, written
 * into the callee's memory on the callee's core (kernel prep step). */
typedef struct {
    const char* target;
    int         n, failed;
    int         arg[MAX_ARGS];
    uint32_t    len[MAX_ARGS];
    uint8_t     bytes[MAX_ARGS][STR_MAX];
} plan_strs;

static void strs_prep(void* user, wasm_val* args, int n_args) {
    plan_strs* st = (plan_strs*)user;
    for (int k = 0; k < st->n; k++) {
        if (st->arg[k] >= n_args || !g_cfg.bridge_str) continue;
        uint32_t dest = 0;
        int rc = g_cfg.bridge_str(st->target, st->bytes[k], st->len[k], &dest);
        if (rc < 0) st->failed = 1;
        if (rc == 0) args[st->arg[k]].v.i32 = (int32_t)dest;
        /* rc 1: a host service reads the caller's memory: keep the address */
    }
}

static int read_i32(uint32_t addr, int32_t* out) {
    uint8_t b[4];
    size_t got = 0;
    if (!g_cfg.mem_read || g_cfg.mem_read(NULL, addr, b, 4, &got) != 0 || got != 4) return -1;
    *out = (int32_t)((uint32_t)b[0] | ((uint32_t)b[1] << 8) |
                     ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24));
    return 0;
}

static int read_str(uint32_t addr, uint8_t* out, uint32_t* len) {
    size_t got = 0;
    if (g_cfg.mem_read(NULL, addr, out, STR_MAX - 1, &got) != 0) return -1;
    uint32_t n = 0;
    while (n < got && out[n]) n++;
    out[n] = 0;
    *len = n + 1;
    return 0;
}

static void step_done(plan_state* ps, int state, int params) {
    if (ps->n_steps < MAX_STEPS) {
        ps->result[ps->n_steps] = ps->last;
        ps->state[ps->n_steps]  = (int8_t)state;
        ps->params[ps->n_steps] = (int8_t)params;
    }
    ps->n_steps++;
}

/* Returns 0, or -1 if the plan is malformed (it stops there). */
static int exec_plan(plan_state* ps, uint32_t addr, uint32_t len) {
    if (len % 4) return -1;
    uint32_t pos = addr, end = addr + len;
    uint32_t res_mask = 0, str_mask = 0;
#define RD(v) do { if (pos >= end || read_i32(pos, &(v)) != 0) return -1; pos += 4; } while (0)
    while (pos < end) {
        int32_t op;
        RD(op);
        if (op == 5) {
            int32_t a, b;
            RD(a); RD(b);
            res_mask = (uint32_t)a; str_mask = (uint32_t)b;
            continue;
        }
        if (op == 3) {
            int32_t v;
            RD(v);
            ps->last = v;
            step_done(ps, 3, -1);
            res_mask = str_mask = 0;
            continue;
        }
        if (op == 4) {
            int32_t s, d, w;
            RD(s); RD(d); RD(w);
            weight_set((uint32_t)s, (uint32_t)d, w);
            step_done(ps, 3, -1);
            res_mask = str_mask = 0;
            continue;
        }
        if (op != 1 && op != 2) {
            printf("[plan] unknown op %d\n", (int)op);
            return -1;
        }
        int32_t cond = 0, fh, argc;
        if (op == 2) RD(cond);
        RD(fh); RD(argc);
        if (argc < 0 || argc > MAX_ARGS) return -1;
        wasm_val args[MAX_ARGS];
        for (int i = 0; i < argc; i++) {
            RD(args[i].v.i32);
            args[i].t = WT_I32;
        }
        uint32_t rm = res_mask, sm = str_mask;
        res_mask = str_mask = 0;
        if (op == 2 && ps->last != cond) { step_done(ps, 0, -1); continue; }

        char mname[64], fname[64];
        int np = -1, ret = 0;
        int nf = find_function((uint32_t)fh, mname, sizeof mname, fname, sizeof fname, &np, &ret);
        if (nf != 1) {
            ps->last = -1; step_done(ps, nf ? -1 : -2, -1); continue;
        }
        if (np != argc) {
            ps->last = -1; step_done(ps, -3, np); continue;
        }
        plan_strs* strs = NULL;
        for (int i = 0; i < argc; i++) {
            if (rm & (1u << i)) args[i].v.i32 = ps->last;
            else if (sm & (1u << i)) {
                if (!strs && (strs = calloc(1, sizeof *strs)) == NULL) break;
                if (read_str((uint32_t)args[i].v.i32, strs->bytes[strs->n],
                             &strs->len[strs->n]) != 0) continue;
                strs->arg[strs->n++] = i;
            }
        }
        wasm_val out;
        out.t = WT_I32; out.v.i32 = 0;
        if (strs) strs->target = mname;
        int rc = kernel_call_prep(g_k, mname, fname, args, argc, &out,
                                  strs ? strs_prep : NULL, strs);
        int failed = strs && strs->failed;
        free(strs);
        if (rc != K_OK || failed) {
            printf("[plan] %s: %s\n", fname,
                   rc != K_OK ? kernel_strerror(rc) : "string not copied");
            ps->last = -1;
            step_done(ps, -4, np);
        } else if (ret) {
            ps->last = out.v.i32;
            step_done(ps, 1, np);
        } else {
            step_done(ps, 2, np);
        }
    }
#undef RD
    return 0;
}

/* ─── Host functions ─────────────────────────────────────────────── */

#define RET(x) do { if (result) { result->t = WT_I32; result->v.i32 = (x); } return K_OK; } while (0)

static int hp_run(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user;
    if (n_args != 2) RET(-1);
    plan_state* ps = &g_ps[kernel_core_id()];
    ps->last = 0;
    ps->n_steps = 0;
    int rc = exec_plan(ps, (uint32_t)args[0].v.i32, (uint32_t)args[1].v.i32);
    RET(rc == 0 ? ps->last : -1);
}

static int hp_result(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user; (void)args; (void)n_args;
    RET(g_ps[kernel_core_id()].last);
}

static int hp_step(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user;
    plan_state* ps = &g_ps[kernel_core_id()];
    int i = n_args == 2 ? args[0].v.i32 : -1;
    int what = n_args == 2 ? args[1].v.i32 : -1;
    if (i < 0 || i >= ps->n_steps || i >= MAX_STEPS) RET(what == 1 ? 0 : -1);
    if (what == 0) RET(ps->result[i]);
    if (what == 1) RET(ps->state[i]);
    if (what == 2) RET(ps->params[i]);
    RET(-1);
}

static int hp_hash_name(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user;
    uint8_t buf[64];
    size_t got = 0;
    if (n_args != 1 || !g_cfg.mem_read ||
        g_cfg.mem_read(NULL, (uint32_t)args[0].v.i32, buf, sizeof buf, &got) != 0)
        RET(0);
    size_t n = 0;
    while (n < got && buf[n]) n++;
    RET((int32_t)fnv32_buf(buf, n));
}

static int hp_module_count(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user; (void)args; (void)n_args;
    int n = LK_MODS, c = 0;
    kernel_lock();
    if (kernel_list_modules(g_k, g_mods, &n) == K_OK)
        for (int i = 0; i < n; i++) c += g_mods[i].kind == MODULE_APP;
    kernel_unlock();
    RET(c);
}

static int hp_weight_set(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user; (void)result;
    if (n_args == 3) weight_set((uint32_t)args[0].v.i32, (uint32_t)args[1].v.i32, args[2].v.i32);
    return K_OK;
}

static int hp_weight_get(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user;
    if (n_args != 2) RET(0);
    RET(weight_get((uint32_t)args[0].v.i32, (uint32_t)args[1].v.i32));
}

/* ─── Registration ───────────────────────────────────────────────── */

int host_plan_register(kernel_t* k, const char* module_name,
                       const host_plan_config* cfg) {
    if (!k || !module_name || !cfg) return K_ERR_BAD_ARGS;
    g_k = k;
    g_cfg = *cfg;
    int rc = kernel_register_module(k, module_name, MODULE_DRIVER_INPROC, NULL);
    if (rc != K_OK) return rc;
    static const wasm_type p[3] = { WT_I32, WT_I32, WT_I32 };
    static const struct { const char* name; int np; int ret; native_fn fn; } fns[] = {
        { "host_plan_run",     2, 1, hp_run          },
        { "host_plan_result",  0, 1, hp_result       },
        { "host_plan_step",    2, 1, hp_step         },
        { "host_hash_name",    1, 1, hp_hash_name    },
        { "host_module_count", 0, 1, hp_module_count },
        { "host_weight_set",   3, 0, hp_weight_set   },
        { "host_weight_get",   2, 1, hp_weight_get   },
    };
    for (size_t i = 0; i < sizeof fns / sizeof *fns; i++) {
        rc = kernel_register_function(k, module_name, fns[i].name,
                                      fns[i].np ? p : NULL, fns[i].np,
                                      fns[i].ret ? WT_I32 : WT_VOID, fns[i].fn, 0, NULL);
        if (rc != K_OK) { kernel_unregister_module(k, module_name); return rc; }
    }
    return kernel_mark_ready(k, module_name);
}
