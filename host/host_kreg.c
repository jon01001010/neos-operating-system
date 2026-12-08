/* host_kreg.c — kernel registry introspection. */

#include "host_kreg.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ─── Per-registration state ──────────────────────────────────────────── */

typedef struct kreg_state {
    char*                module_name;   /* owned */
    kernel_t*            kernel;
    host_kreg_config     cfg;
    struct kreg_state*   next;
} kreg_state;

static kreg_state* g_states = NULL;

/* Read NUL-terminated name from caller memory. Returns 0 on success
 * with name buffer NUL-terminated, non-zero on failure. */
#define KREG_NAME_MAX 64
static int read_caller_name(kreg_state* s, uint32_t addr,
                            char* name_out) {
    if (!s->cfg.mem_read) return -1;
    uint8_t buf[KREG_NAME_MAX];
    size_t got = 0;
    int rc = s->cfg.mem_read(s->cfg.mem_user, addr, buf, sizeof(buf) - 1, &got);
    if (rc != 0) return -1;
    if (got >= sizeof(buf)) got = sizeof(buf) - 1;
    /* mem_read may have stopped at NUL or hit max; either way buf may
     * not contain a NUL — but read above stopped at first NUL so it's
     * safe to copy got bytes and append our own NUL. */
    memcpy(name_out, buf, got);
    name_out[got] = 0;
    return 0;
}

/* Write up to max_len bytes from src into caller memory at addr.
 * Does NOT write a trailing NUL. Returns bytes actually written, or
 * -1 on failure. */
static int write_caller_bytes(kreg_state* s, uint32_t addr,
                              const char* src, size_t src_len,
                              size_t max_len) {
    if (!s->cfg.mem_write) return -1;
    size_t n = src_len < max_len ? src_len : max_len;
    if (n == 0) return 0;
    int rc = s->cfg.mem_write(s->cfg.mem_user, addr,
                              (const uint8_t*)src, n);
    if (rc != 0) return -1;
    return (int)n;
}

/* ─── Function bodies ─────────────────────────────────────────────────── */

/* host_kmod_count() -> i32 */
static int kr_kmod_count(void* user, const wasm_val* args, int n_args,
                         wasm_val* result) {
    (void)args; (void)n_args;
    kreg_state* s = (kreg_state*)user;
    if (!result) return K_ERR_BAD_ARGS;
    int count = 0;
    int cap = 0;
    /* Two-call dance: first call with count=0 returns required size in
     * count via K_ERR_BAD_ARGS or sets count anyway. The kernel API
     * spec says: pass capacity in *count, get actual back, returns
     * K_ERR_BAD_ARGS if capacity too small. To get the count we call
     * with capacity 0 and ignore the error code; *count will hold the
     * number. */
    cap = 0;
    (void)kernel_list_modules(s->kernel, NULL, &cap);
    count = cap;
    result->t = WT_I32;
    result->v.i32 = count;
    return K_OK;
}

/* host_kmod_name(idx, dst_addr, max_len) -> i32 */
static int kr_kmod_name(void* user, const wasm_val* args, int n_args,
                        wasm_val* result) {
    if (n_args != 3 || args[0].t != WT_I32 || args[1].t != WT_I32 ||
        args[2].t != WT_I32) return K_ERR_BAD_ARGS;
    kreg_state* s = (kreg_state*)user;
    int idx = args[0].v.i32;
    uint32_t dst = (uint32_t)args[1].v.i32;
    int max_len = args[2].v.i32;
    if (idx < 0 || max_len <= 0) {
        if (result) { result->t = WT_I32; result->v.i32 = -1; }
        return K_OK;
    }

    /* Get total count, allocate temp buffer, fetch all module_info, pick idx. */
    int cap = 0;
    (void)kernel_list_modules(s->kernel, NULL, &cap);
    if (idx >= cap) {
        if (result) { result->t = WT_I32; result->v.i32 = -1; }
        return K_OK;
    }
    module_info* info = (module_info*)calloc(cap, sizeof(module_info));
    if (!info) {
        if (result) { result->t = WT_I32; result->v.i32 = -1; }
        return K_OK;
    }
    int got = cap;
    int rc = kernel_list_modules(s->kernel, info, &got);
    int wrote = -1;
    if (rc == K_OK && idx < got && info[idx].name) {
        size_t name_len = strlen(info[idx].name);
        wrote = write_caller_bytes(s, dst, info[idx].name, name_len,
                                   (size_t)max_len);
    }
    free(info);
    if (result) { result->t = WT_I32; result->v.i32 = wrote; }
    return K_OK;
}

/* host_kfn_count(name_addr) -> i32 */
static int kr_kfn_count(void* user, const wasm_val* args, int n_args,
                        wasm_val* result) {
    if (n_args != 1 || args[0].t != WT_I32) return K_ERR_BAD_ARGS;
    kreg_state* s = (kreg_state*)user;
    char name[KREG_NAME_MAX];
    int rc = read_caller_name(s, (uint32_t)args[0].v.i32, name);
    if (rc != 0 || !name[0]) {
        if (result) { result->t = WT_I32; result->v.i32 = -1; }
        return K_OK;
    }
    int cap = 0;
    rc = kernel_list_functions(s->kernel, name, NULL, &cap);
    /* rc may be K_ERR_BAD_ARGS (because cap was 0) — that's expected. The
     * cap arg gets set to the required size. If module doesn't exist,
     * we'd see K_ERR_NO_SUCH_MODULE. */
    if (rc == K_ERR_NO_SUCH_MODULE) {
        if (result) { result->t = WT_I32; result->v.i32 = -1; }
        return K_OK;
    }
    if (result) { result->t = WT_I32; result->v.i32 = cap; }
    return K_OK;
}

/* host_kfn_name(name_addr, idx, dst_addr, max_len) -> i32 */
static int kr_kfn_name(void* user, const wasm_val* args, int n_args,
                       wasm_val* result) {
    if (n_args != 4 ||
        args[0].t != WT_I32 || args[1].t != WT_I32 ||
        args[2].t != WT_I32 || args[3].t != WT_I32) return K_ERR_BAD_ARGS;
    kreg_state* s = (kreg_state*)user;
    char modname[KREG_NAME_MAX];
    int rc = read_caller_name(s, (uint32_t)args[0].v.i32, modname);
    int idx = args[1].v.i32;
    uint32_t dst = (uint32_t)args[2].v.i32;
    int max_len = args[3].v.i32;
    if (rc != 0 || !modname[0] || idx < 0 || max_len <= 0) {
        if (result) { result->t = WT_I32; result->v.i32 = -1; }
        return K_OK;
    }
    int cap = 0;
    rc = kernel_list_functions(s->kernel, modname, NULL, &cap);
    if (rc == K_ERR_NO_SUCH_MODULE || idx >= cap) {
        if (result) { result->t = WT_I32; result->v.i32 = -1; }
        return K_OK;
    }
    fn_info* info = (fn_info*)calloc(cap, sizeof(fn_info));
    if (!info) {
        if (result) { result->t = WT_I32; result->v.i32 = -1; }
        return K_OK;
    }
    int got = cap;
    rc = kernel_list_functions(s->kernel, modname, info, &got);
    int wrote = -1;
    if (rc == K_OK && idx < got && info[idx].name) {
        size_t fn_len = strlen(info[idx].name);
        wrote = write_caller_bytes(s, dst, info[idx].name, fn_len,
                                   (size_t)max_len);
    }
    free(info);
    if (result) { result->t = WT_I32; result->v.i32 = wrote; }
    return K_OK;
}

/* host_kfn_params(name_addr, idx) -> i32
 * The parameter count of function #idx of the module, plus 256 if the
 * function returns a value; -1 if there is no such function. */
static int kr_kfn_params(void* user, const wasm_val* args, int n_args,
                         wasm_val* result) {
    if (n_args != 2) return K_ERR_BAD_ARGS;
    kreg_state* s = (kreg_state*)user;
    char modname[KREG_NAME_MAX];
    int idx = args[1].v.i32;
    int32_t out = -1;
    if (read_caller_name(s, (uint32_t)args[0].v.i32, modname) == 0 && modname[0] && idx >= 0) {
        int cap = 0;
        int rc = kernel_list_functions(s->kernel, modname, NULL, &cap);
        fn_info* info = rc != K_ERR_NO_SUCH_MODULE && idx < cap
                      ? (fn_info*)calloc((size_t)cap, sizeof(fn_info)) : NULL;
        int got = cap;
        if (info && kernel_list_functions(s->kernel, modname, info, &got) == K_OK && idx < got)
            out = info[idx].n_params + (info[idx].ret != WT_VOID ? 256 : 0);
        free(info);
    }
    if (result) { result->t = WT_I32; result->v.i32 = out; }
    return K_OK;
}

/* ─── Counting and clamps ─────────────────────────────────────────────
 * What the kernel counts of every module, and its clamp (kernel.h,
 * "Counting and clamps"). A module is named by its index, as
 * host_kmod_name numbers them. */

#define RET(x) do { if (result) { result->t = WT_I32; result->v.i32 = (x); } return K_OK; } while (0)

/* host_kstat(index, what) -> i32: kernel_stat (KS_* in kernel.h);
 * index -1: the id of core `what`, -1 past the last core. */
static int kr_kstat(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    kreg_state* s = (kreg_state*)user;
    if (n_args != 2) RET(-1);
    RET(kernel_stat(s->kernel, args[0].v.i32, args[1].v.i32));
}

/* host_kstat_fn(index, i, dst, max) -> i32: the i-th function module
 * `index` calls most (0 the most), its name at dst NUL-terminated; the
 * number of calls, -1 if there is none. */
static int kr_kstat_fn(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    kreg_state* s = (kreg_state*)user;
    if (n_args != 4 || args[3].v.i32 <= 0) RET(-1);
    char name[64];
    int n = kernel_stat_top(s->kernel, args[0].v.i32, args[1].v.i32, name, sizeof name);
    if (n >= 0) {
        size_t l = strlen(name);
        if (l > (size_t)args[3].v.i32 - 1) l = (size_t)args[3].v.i32 - 1;
        name[l] = 0;
        if (write_caller_bytes(s, (uint32_t)args[2].v.i32, name, l + 1, l + 1) < 0) n = -1;
    }
    RET(n);
}

/* host_kstat_row(index, dst, n) -> i32: what 0 .. n-1 of host_kstat in
 * one call, as n i32s at dst (a module that reads them all for every
 * module asks once per module). Returns n, or -1 if there is no such
 * module. */
static int kr_kstat_row(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    kreg_state* s = (kreg_state*)user;
    if (n_args != 3) RET(-1);
    int n = args[2].v.i32, idx = args[0].v.i32;
    if (n > KS_COUNT) n = KS_COUNT;
    if (n <= 0 || idx < 0 || kernel_stat(s->kernel, idx, KS_KIND) < 0) RET(-1);
    uint8_t buf[KS_COUNT * 4];
    for (int w = 0; w < n; w++) {
        uint32_t v = (uint32_t)kernel_stat(s->kernel, idx, w);
        buf[w * 4] = (uint8_t)v; buf[w * 4 + 1] = (uint8_t)(v >> 8);
        buf[w * 4 + 2] = (uint8_t)(v >> 16); buf[w * 4 + 3] = (uint8_t)(v >> 24);
    }
    if (write_caller_bytes(s, (uint32_t)args[1].v.i32, (const char*)buf,
                           (size_t)n * 4, (size_t)n * 4) < 0) RET(-1);
    RET(n);
}

/* host_kmod_index(name) -> i32: the index of the module, -1 if none. */
static int kr_kmod_index(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    kreg_state* s = (kreg_state*)user;
    char name[KREG_NAME_MAX];
    if (n_args != 1 || read_caller_name(s, (uint32_t)args[0].v.i32, name) != 0) RET(-1);
    RET(kernel_module_index(s->kernel, name));
}

/* host_caller(dst, max) -> i32: the name of the module that called the
 * function now running (its length), -1 if none. */
static int kr_caller(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    kreg_state* s = (kreg_state*)user;
    char name[KREG_NAME_MAX];
    int max = n_args == 2 ? args[1].v.i32 : 0;
    if (max <= 0 || kernel_caller(s->kernel, name, sizeof name) != 0) RET(-1);
    int l = (int)strlen(name);
    if (l > max - 1) l = max - 1;
    name[l] = 0;
    if (write_caller_bytes(s, (uint32_t)args[0].v.i32, name, (size_t)l + 1, (size_t)l + 1) < 0) RET(-1);
    RET(l);
}

/* host_clamp_set(name, level, budget) -> i32
 * level 0 open, 1 limited, 2 own, 3 hard; budget: calls per second (0
 * none). name "*": the clamp of modules registered from now on. 0 done,
 * -1 no such module (or a bad level), -2 refused: the caller is
 * clamped. */
static int kr_clamp_set(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    kreg_state* s = (kreg_state*)user;
    char name[KREG_NAME_MAX];
    if (n_args != 3 || read_caller_name(s, (uint32_t)args[0].v.i32, name) != 0) RET(-1);
    int rc = kernel_clamp(s->kernel, name, args[1].v.i32, args[2].v.i32);
    RET(rc == K_OK ? 0 : rc == K_ERR_REFUSED ? -2 : -1);
}

/* host_clamp_allow(name, fn) -> i32: fn goes on the module's allow list
 * (used while it is hard); "" clears the list; a name ending in '*'
 * allows every function that starts so. 0 done, -1 no such module or
 * the list is full, -2 refused. */
static int kr_clamp_allow(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    kreg_state* s = (kreg_state*)user;
    char name[KREG_NAME_MAX], fn[KREG_NAME_MAX];
    if (n_args != 2 || read_caller_name(s, (uint32_t)args[0].v.i32, name) != 0
        || read_caller_name(s, (uint32_t)args[1].v.i32, fn) != 0) RET(-1);
    int rc = kernel_clamp_allow(s->kernel, name, fn);
    RET(rc == K_OK ? 0 : rc == K_ERR_REFUSED ? -2 : -1);
}

/* ─── Registration ────────────────────────────────────────────────────── */

int host_kreg_register(kernel_t* k, const char* module_name,
                       const host_kreg_config* cfg) {
    if (!k || !module_name || !cfg) return K_ERR_BAD_ARGS;

    kreg_state* s = calloc(1, sizeof(kreg_state));
    if (!s) return K_ERR_OOM;
    s->module_name = strdup(module_name);
    s->kernel = k;
    s->cfg = *cfg;

    int rc = kernel_register_module(k, module_name, MODULE_DRIVER_INPROC, NULL);
    if (rc != K_OK) goto fail;

    wasm_type i32 = WT_I32;
    wasm_type sig3[3] = {WT_I32, WT_I32, WT_I32};
    wasm_type sig4[4] = {WT_I32, WT_I32, WT_I32, WT_I32};

    rc = kernel_register_function(k, module_name, "host_kmod_count",
                                  NULL, 0, WT_I32, kr_kmod_count, 0, s);
    if (rc != K_OK) goto fail;
    rc = kernel_register_function(k, module_name, "host_kmod_name",
                                  sig3, 3, WT_I32, kr_kmod_name, 0, s);
    if (rc != K_OK) goto fail;
    rc = kernel_register_function(k, module_name, "host_kfn_count",
                                  &i32, 1, WT_I32, kr_kfn_count, 0, s);
    if (rc != K_OK) goto fail;
    rc = kernel_register_function(k, module_name, "host_kfn_name",
                                  sig4, 4, WT_I32, kr_kfn_name, 0, s);
    if (rc != K_OK) goto fail;

    rc = kernel_register_function(k, module_name, "host_kfn_params",
                                  sig3, 2, WT_I32, kr_kfn_params, 0, s);
    if (rc != K_OK) goto fail;

    rc = kernel_register_function(k, module_name, "host_kstat",
                                  sig4, 2, WT_I32, kr_kstat, 0, s);
    if (rc == K_OK) rc = kernel_register_function(k, module_name, "host_kstat_fn",
                                  sig4, 4, WT_I32, kr_kstat_fn, 0, s);
    if (rc == K_OK) rc = kernel_register_function(k, module_name, "host_kstat_row",
                                  sig4, 3, WT_I32, kr_kstat_row, 0, s);
    if (rc == K_OK) rc = kernel_register_function(k, module_name, "host_kmod_index",
                                  sig4, 1, WT_I32, kr_kmod_index, 0, s);
    if (rc == K_OK) rc = kernel_register_function(k, module_name, "host_clamp_set",
                                  sig4, 3, WT_I32, kr_clamp_set, 0, s);
    if (rc == K_OK) rc = kernel_register_function(k, module_name, "host_clamp_allow",
                                  sig4, 2, WT_I32, kr_clamp_allow, 0, s);
    if (rc == K_OK) rc = kernel_register_function(k, module_name, "host_caller",
                                  sig4, 2, WT_I32, kr_caller, 0, s);
    if (rc != K_OK) goto fail;

    rc = kernel_mark_ready(k, module_name);
    if (rc != K_OK) goto fail;

    s->next = g_states;
    g_states = s;
    return K_OK;

fail:
    kernel_unregister_module(k, module_name);
    free(s->module_name);
    free(s);
    return rc;
}

void host_kreg_shutdown(kernel_t* k, const char* module_name) {
    if (!module_name) return;
    kreg_state** pp = &g_states;
    while (*pp) {
        if (!strcmp((*pp)->module_name, module_name)) {
            kreg_state* dead = *pp;
            *pp = dead->next;
            if (k) kernel_unregister_module(k, module_name);
            free(dead->module_name);
            free(dead);
            return;
        }
        pp = &(*pp)->next;
    }
}
