/* nb_runtime.c — backend dispatch for app execution.
 *
 * Default backend is the bytecode interpreter from nb_interp.c, which
 * needs no external dependencies. WAMR support compiles in when
 * -DNB_RT_USE_WAMR is set; you must link against libvmlib.
 */

#include "nb_runtime.h"

#define NB_CALL_INSN_BUDGET 50000000
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ─── Backend availability ───────────────────────────────────────────── */

int nb_runtime_backend_available(nb_rt_backend b) {
    switch (b) {
        case NB_RT_BACKEND_INTERP:   return 1;
#ifdef NB_RT_USE_WAMR
        case NB_RT_BACKEND_WAMR:     return 1;
#else
        case NB_RT_BACKEND_WAMR:     return 0;
#endif
        case NB_RT_BACKEND_WASMTIME: return 0;
        default: return 0;
    }
}

const char* nb_runtime_backend_name(nb_rt_backend b) {
    switch (b) {
        case NB_RT_BACKEND_INTERP:   return "interp";
        case NB_RT_BACKEND_WAMR:     return "wamr";
        case NB_RT_BACKEND_WASMTIME: return "wasmtime";
        default: return "unknown";
    }
}

/* ─── Runtime struct ─────────────────────────────────────────────────── */

struct nb_runtime {
    nb_rt_backend backend;

    /* INTERP backend state */
    nb_program*   prog;       /* owned */

    /* Exports cache (borrowed pointers from prog) */
    char**        exports;    /* owned vec of strdup'd names */
    int           n_exports;

    /* Optional engine-specific opaque handle (e.g., wamr module) */
    void*         engine_handle;

    /* Instructions one call may execute before it traps; 0 = default. */
    int           budget;
};

/* ─── Vec helper (just for exports list) ─────────────────────────────── */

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

/* ─── INTERP backend ─────────────────────────────────────────────────── */

static nb_runtime* load_interp(const nb_bytecode* bc,
                               const nb_host_binding* hb, int nhb) {
    nb_runtime* rt = calloc(1, sizeof(nb_runtime));
    if (!rt) return NULL;
    rt->backend = NB_RT_BACKEND_INTERP;
    rt->prog = nb_program_link(bc, hb, nhb);
    if (!rt->prog) { free(rt); return NULL; }

    /* Build exports list — for the interp backend, the bytecode metadata
     * tells us which functions exist. We don't have an explicit export
     * flag in nb_emit_bytecode (that would require parser context).
     * For now: every function is "callable", which matches reality —
     * the kernel's permission model controls what apps can actually
     * reach. */
    rt->exports = vec_new(sizeof(char*));
    if (!rt->exports) { nb_runtime_free(rt); return NULL; }
    int nf = nb_bytecode_func_count(bc);
    for (int i = 0; i < nf; i++) {
        const nb_emitted_func* f = nb_bytecode_func(bc, i);
        char* dup = strdup(f->name);
        if (!dup) { nb_runtime_free(rt); return NULL; }
        void* nv = vpush(rt->exports, &dup);
        if (!nv) { free(dup); nb_runtime_free(rt); return NULL; }
        rt->exports = nv;
    }
    rt->n_exports = nf;
    return rt;
}

static int invoke_interp(nb_runtime* rt, const char* fn,
                         const int32_t* args, int n_args,
                         int32_t* out_v, int* out_returns,
                         int* trapped,
                         char* trap_msg, size_t trap_msg_sz) {
    if (!rt->prog) {                     /* parked: the shell wakes it first */
        *trapped = 1;
        if (trap_msg) snprintf(trap_msg, trap_msg_sz, "module parked");
        return -1;
    }
    nb_interp_opts opts = {0};
    /* A runaway module must not hang the system: one call may execute at
     * most this many instructions before it traps. */
    opts.instructions_max = rt->budget > 0 ? rt->budget : NB_CALL_INSN_BUDGET;
    nb_interp_result r = nb_interp_call(rt->prog, fn, args, n_args, &opts);
    *trapped = r.trapped;
    *out_returns = r.returns;
    if (out_v) *out_v = r.value;
    if (trap_msg && trap_msg_sz > 0) {
        snprintf(trap_msg, trap_msg_sz, "%s", opts.trap_msg);
    }
    return r.trapped ? -1 : 0;
}

/* ─── WAMR backend (compiled out by default) ─────────────────────────── */

#ifdef NB_RT_USE_WAMR
#include "wasm_export.h"

/* The WAMR backend is intentionally simple. Real production code would
 * also handle: per-instance memory limits via os_set_signal_handler,
 * stack size tuning, AOT compilation paths, and host-function trampolines
 * built with libffi for variadic signatures. For now we cover the common
 * case: i32-only signatures, fixed stack size. */

typedef struct {
    wasm_module_t  mod;
    wasm_module_inst_t inst;
    wasm_exec_env_t env;
    /* Bytecode buffer must outlive the module. */
    uint8_t* wasm_bytes;
    size_t   wasm_size;
} wamr_state;

/* Translate our nb_bytecode into raw WASM by going through nb_emit_wasm.
 * Avoids duplicating opcode encoding here.
 * Note: this does require access to the nb_module — but we only have
 * nb_bytecode in our hand. Until we extend nb_emit_bytecode to record
 * the source nb_module, the WAMR backend takes a separate raw-WASM
 * loader path; see nb_runtime_load_wasm() below. */

static nb_runtime* load_wamr_raw(const uint8_t* wasm, size_t n,
                                 const nb_host_binding* hb, int nhb) {
    /* Initialize once-per-process. Real code would refcount this. */
    static int wamr_inited = 0;
    if (!wamr_inited) {
        if (!wasm_runtime_init()) return NULL;
        wamr_inited = 1;
    }

    nb_runtime* rt = calloc(1, sizeof(nb_runtime));
    if (!rt) return NULL;
    rt->backend = NB_RT_BACKEND_WAMR;

    wamr_state* ws = calloc(1, sizeof(wamr_state));
    if (!ws) { free(rt); return NULL; }
    ws->wasm_bytes = malloc(n);
    if (!ws->wasm_bytes) { free(ws); free(rt); return NULL; }
    memcpy(ws->wasm_bytes, wasm, n);
    ws->wasm_size = n;

    /* Register host functions as native imports. */
    /* WAMR expects a NativeSymbol[] with signature strings. We assume
     * all i32 here for simplicity; production code would build sig
     * strings from hb[i].n_params and returns. */
    NativeSymbol* sym = NULL;
    if (nhb > 0) {
        sym = calloc(nhb, sizeof(NativeSymbol));
        if (!sym) { free(ws->wasm_bytes); free(ws); free(rt); return NULL; }
        for (int i = 0; i < nhb; i++) {
            sym[i].symbol = hb[i].name;
            sym[i].func_ptr = (void*)hb[i].fn;
            /* Sig: '(' + n_params * 'i' + ')' + (returns ? 'i' : '') */
            char sigbuf[32];
            int j = 0;
            sigbuf[j++] = '(';
            for (int k = 0; k < hb[i].n_params && j < 28; k++) sigbuf[j++] = 'i';
            sigbuf[j++] = ')';
            if (hb[i].returns) sigbuf[j++] = 'i';
            sigbuf[j] = 0;
            sym[i].signature = strdup(sigbuf);
            sym[i].attachment = hb[i].user;
        }
        if (!wasm_runtime_register_natives("env", sym, nhb)) {
            for (int i = 0; i < nhb; i++) free((char*)sym[i].signature);
            free(sym);
            free(ws->wasm_bytes); free(ws); free(rt);
            return NULL;
        }
    }

    char err[256] = {0};
    ws->mod = wasm_runtime_load(ws->wasm_bytes, (uint32_t)ws->wasm_size,
                                err, sizeof(err));
    if (!ws->mod) {
        free(ws->wasm_bytes); free(ws); free(rt);
        return NULL;
    }
    ws->inst = wasm_runtime_instantiate(ws->mod, 64*1024, 64*1024, err, sizeof(err));
    if (!ws->inst) {
        wasm_runtime_unload(ws->mod);
        free(ws->wasm_bytes); free(ws); free(rt);
        return NULL;
    }
    ws->env = wasm_runtime_create_exec_env(ws->inst, 64*1024);
    if (!ws->env) {
        wasm_runtime_deinstantiate(ws->inst);
        wasm_runtime_unload(ws->mod);
        free(ws->wasm_bytes); free(ws); free(rt);
        return NULL;
    }
    rt->engine_handle = ws;
    /* Building the export list from a WAMR module requires walking the
     * export section; WAMR doesn't expose a tidy enumerator pre-1.x.
     * Future work: parse the wasm bytes directly to enumerate exports.
     * For now, leave exports empty — caller invokes by name. */
    rt->exports = vec_new(sizeof(char*));
    rt->n_exports = 0;
    return rt;
}

static int invoke_wamr(nb_runtime* rt, const char* fn,
                       const int32_t* args, int n_args,
                       int32_t* out_v, int* out_returns,
                       int* trapped, char* trap_msg, size_t tms) {
    wamr_state* ws = (wamr_state*)rt->engine_handle;
    wasm_function_inst_t f = wasm_runtime_lookup_function(ws->inst, fn, NULL);
    if (!f) {
        *trapped = 1;
        if (trap_msg) snprintf(trap_msg, tms, "no such export: %s", fn);
        return -1;
    }
    /* WAMR call: args are uint32 array; results in same buffer. */
    uint32_t buf[16];
    if (n_args > 16) {
        *trapped = 1;
        if (trap_msg) snprintf(trap_msg, tms, "too many args");
        return -1;
    }
    for (int i = 0; i < n_args; i++) buf[i] = (uint32_t)args[i];
    if (!wasm_runtime_call_wasm(ws->env, f, n_args, buf)) {
        *trapped = 1;
        if (trap_msg) snprintf(trap_msg, tms, "%s",
                               wasm_runtime_get_exception(ws->inst));
        return -1;
    }
    *trapped = 0;
    /* Detecting whether function returns requires querying the WASM
     * type. For now: check first slot. Future: introspect wasm type. */
    if (out_v) *out_v = (int32_t)buf[0];
    *out_returns = 1;
    return 0;
}

static void free_wamr(nb_runtime* rt) {
    wamr_state* ws = (wamr_state*)rt->engine_handle;
    if (!ws) return;
    if (ws->env) wasm_runtime_destroy_exec_env(ws->env);
    if (ws->inst) wasm_runtime_deinstantiate(ws->inst);
    if (ws->mod) wasm_runtime_unload(ws->mod);
    free(ws->wasm_bytes);
    free(ws);
}

#endif /* NB_RT_USE_WAMR */

/* ─── Public API ─────────────────────────────────────────────────────── */

nb_runtime* nb_runtime_load(nb_rt_backend prefer,
                            const nb_bytecode* bc,
                            const nb_host_binding* hb, int nhb,
                            nb_rt_backend* actual) {
    if (!bc) return NULL;

    /* Decide actual backend: if requested is unavailable, fall back. */
    nb_rt_backend chosen = prefer;
    if (!nb_runtime_backend_available(chosen))
        chosen = NB_RT_BACKEND_INTERP;

    nb_runtime* rt = NULL;
    switch (chosen) {
        case NB_RT_BACKEND_INTERP:
            rt = load_interp(bc, hb, nhb);
            break;
#ifdef NB_RT_USE_WAMR
        case NB_RT_BACKEND_WAMR:
            /* WAMR needs raw WASM bytes — generate them via nb_emit_wasm.
             * That requires the AST, which we don't have here. So WAMR
             * loading from nb_bytecode falls back to INTERP for now;
             * use nb_runtime_load_wasm() to load raw .wasm bytes. */
            rt = load_interp(bc, hb, nhb);
            chosen = NB_RT_BACKEND_INTERP;
            break;
#endif
        default:
            rt = load_interp(bc, hb, nhb);
            chosen = NB_RT_BACKEND_INTERP;
            break;
    }
    if (actual) *actual = chosen;
    return rt;
}

void nb_runtime_free(nb_runtime* rt) {
    if (!rt) return;
    if (rt->prog) nb_program_free(rt->prog);
#ifdef NB_RT_USE_WAMR
    if (rt->backend == NB_RT_BACKEND_WAMR) free_wamr(rt);
#endif
    int n = (int)vlen(rt->exports);
    for (int i = 0; i < n; i++) free(rt->exports[i]);
    vfree(rt->exports);
    free(rt);
}

void nb_runtime_park(nb_runtime* rt) {
    if (!rt) return;
    if (rt->prog) nb_program_free(rt->prog);
    rt->prog = NULL;
#ifdef NB_RT_USE_WAMR
    if (rt->backend == NB_RT_BACKEND_WAMR) free_wamr(rt);
#endif
    int n = (int)vlen(rt->exports);
    for (int i = 0; i < n; i++) free(rt->exports[i]);
    vfree(rt->exports);
    rt->exports = NULL;
    rt->n_exports = 0;
}

nb_runtime* nb_runtime_new_parked(void) {
    nb_runtime* rt = calloc(1, sizeof(nb_runtime));
    if (rt) rt->backend = NB_RT_BACKEND_INTERP;
    return rt;
}

int nb_runtime_parked(const nb_runtime* rt) {
    return rt && !rt->prog && !rt->engine_handle;
}

void nb_runtime_adopt(nb_runtime* rt, nb_runtime* fresh) {
    if (!rt || !fresh) return;
    nb_runtime_park(rt);
    int budget = rt->budget;
    *rt = *fresh;
    if (!rt->budget) rt->budget = budget;
    free(fresh);                  /* the contents now belong to rt */
}

nb_rt_backend nb_runtime_backend(const nb_runtime* rt) {
    return rt ? rt->backend : NB_RT_BACKEND_INTERP;
}

int nb_runtime_invoke(nb_runtime* rt, const char* fn,
                      const int32_t* args, int n_args,
                      int32_t* out_v, int* out_returns,
                      int* trapped, char* trap_msg, size_t tms) {
    if (!rt || !fn) {
        if (trapped) *trapped = 1;
        if (trap_msg) snprintf(trap_msg, tms, "null runtime or function");
        return -1;
    }
    int dummy_trap = 0, dummy_ret = 0;
    if (!trapped) trapped = &dummy_trap;
    if (!out_returns) out_returns = &dummy_ret;
    *trapped = 0;
    *out_returns = 0;

    switch (rt->backend) {
        case NB_RT_BACKEND_INTERP:
            return invoke_interp(rt, fn, args, n_args, out_v,
                                 out_returns, trapped, trap_msg, tms);
#ifdef NB_RT_USE_WAMR
        case NB_RT_BACKEND_WAMR:
            return invoke_wamr(rt, fn, args, n_args, out_v,
                               out_returns, trapped, trap_msg, tms);
#endif
        default:
            *trapped = 1;
            if (trap_msg) snprintf(trap_msg, tms, "backend not implemented");
            return -1;
    }
}

int nb_runtime_mem_read(nb_runtime* rt, uint32_t addr,
                        uint8_t* buf, size_t max_len, size_t* out_len) {
    if (!rt || !rt->prog) return -1;
    return nb_program_mem_read(rt->prog, addr, buf, max_len, out_len);
}

int nb_runtime_mem_write(nb_runtime* rt, uint32_t addr,
                         const uint8_t* buf, size_t len) {
    if (!rt || !rt->prog) return -1;
    return nb_program_mem_write(rt->prog, addr, buf, len);
}

size_t nb_runtime_mem_size(const nb_runtime* rt) {
    if (!rt || !rt->prog) return 0;
    return nb_program_mem_size(rt->prog);
}

size_t nb_runtime_mem_held(const nb_runtime* rt) {
    return rt && rt->prog ? nb_program_mem_held(rt->prog) : 0;
}

size_t nb_runtime_mem_held_most(const nb_runtime* rt) {
    return rt && rt->prog ? nb_program_mem_held_most(rt->prog) : 0;
}

size_t nb_runtime_data_end(const nb_runtime* rt) {
    return rt && rt->prog ? nb_program_data_end(rt->prog) : 0;
}

size_t nb_runtime_mem_trim(nb_runtime* rt) {
    return rt && rt->prog ? nb_program_mem_trim(rt->prog) : 0;
}

int nb_runtime_state_save(nb_runtime* rt, nb_state_io write, void* u) {
    return rt && rt->prog ? nb_program_state_save(rt->prog, write, u) : -1;
}
int nb_runtime_state_load(nb_runtime* rt, nb_state_io read, void* u) {
    return rt && rt->prog ? nb_program_state_load(rt->prog, read, u) : -1;
}
int nb_runtime_mem_busy(const nb_runtime* rt) {
    return rt && rt->prog && nb_mem_busy() == rt->prog;
}

int nb_runtime_mem_grow(nb_runtime* rt, int add_pages) {
    if (!rt || !rt->prog) return -1;
    return nb_program_mem_grow(rt->prog, add_pages);
}

/* Apply the module's "// memory: N" header directive. Must be called
 * before the runtime's first memory operation (else the default 1 page
 * has already been allocated and the request is a no-op). The shell
 * loader is the natural caller — right after nb_runtime_load and before
 * any function invocation. */
void nb_runtime_set_initial_pages(nb_runtime* rt, int pages) {
    if (!rt || !rt->prog) return;
    nb_program_set_initial_pages(rt->prog, pages);
}

int nb_runtime_export_count(const nb_runtime* rt) {
    return rt ? rt->n_exports : 0;
}
const char* nb_runtime_export_name(const nb_runtime* rt, int i) {
    if (!rt || i < 0 || i >= rt->n_exports) return NULL;
    return rt->exports[i];
}

/* A module whose header says `// budget: N` may run N instructions per
 * call instead of the default (a large game needs more per frame). */
void nb_runtime_set_mem_limits(nb_runtime* rt, int max_pages, struct nb_mem_pool* pool) {
    if (rt && rt->prog) nb_program_set_mem_limits(rt->prog, max_pages, pool);
}

void nb_runtime_set_budget(nb_runtime* rt, int instructions) {
    if (rt) rt->budget = instructions > 0 ? instructions : 0;
}

int nb_runtime_compile_native(nb_runtime* rt, nb_native_info* info) {
    if (!rt || !rt->prog) {
        if (info) {
            memset(info, 0, sizeof *info);
            snprintf(info->reason, sizeof info->reason, "no program");
        }
        return -1;
    }
    return nb_program_compile_native(rt->prog, info);
}
