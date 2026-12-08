/* host_dispatch.c — calls through the kernel by the function's name
 * only: host_call, host_post, host_call_ok, host_providers. No caller
 * names a module; the kernel finds the one that provides the function.
 *
 * Reads the names and args[] from the caller's linear memory and calls
 * through the kernel.
 *
 * The kernel trampoline (shell_wasm_invoker) handles g_primary_rt switching
 * so the callee sees its own memory; no extra logic needed here.
 */

#include "host_dispatch.h"
#include "kernel.h"
#include <stdint.h>
#include <string.h>
#include <stdio.h>

typedef struct {
    host_dispatch_config cfg;
} hd_state;

static hd_state g_state;

/* Kernel result of the most recent host_call / host_post, so a caller
 * can tell a failed call from one that returned -1. Read with
 * host_call_ok(). */
static int g_last_rc[K_MAX_CORES];      /* per core */

static int hd_call_ok(void* user, const wasm_val* args, int n_args,
                      wasm_val* result) {
    (void)user; (void)args; (void)n_args;
    if (result) { result->t = WT_I32; result->v.i32 = (g_last_rc[kernel_core_id()] == K_OK); }
    return K_OK;
}

static int read_cstring(uint32_t addr, char* out, size_t max) {
    if (!g_state.cfg.mem_read) return -1;
    size_t got = 0;
    int rc = g_state.cfg.mem_read(g_state.cfg.mem_user, addr,
                                  (uint8_t*)out, max - 1, &got);
    if (rc != 0) return rc;
    out[max - 1] = 0;
    /* trim at first NUL — caller may have given us a longer buffer than
     * the actual string; we need C-style termination */
    for (size_t i = 0; i < got; i++) {
        if (out[i] == 0) return 0;
    }
    out[got] = 0;
    return 0;
}

#define MAX_ARGS 16

/* String arguments of host_call: read from the caller on
 * its core, written into the target's memory on the target's core (the
 * kernel runs strs_prep there, just before the call). */
typedef struct {
    const char* target;
    int         n, failed;
    int         arg[MAX_ARGS];
    uint32_t    len[MAX_ARGS];
    uint8_t     bytes[MAX_ARGS][256];
} str_args;

static void strs_prep(void* user, wasm_val* args, int n_args) {
    str_args* st = (str_args*)user;
    for (int k = 0; k < st->n; k++) {
        if (st->arg[k] >= n_args) continue;
        uint32_t dest = 0;
        int brc = g_state.cfg.bridge_str(st->target, st->bytes[k], st->len[k], &dest);
        if (brc < 0) st->failed = 1;
        /* brc == 1: target is host-side, leave the original
         * caller-memory address; host driver reads via g_primary_rt. */
        if (brc == 0) args[st->arg[k]].v.i32 = (int32_t)dest;
    }
}

kernel_t* g_dispatch_kernel = NULL;

static void ret_i32(wasm_val* result, int32_t v) {
    if (result) { result->t = WT_I32; result->v.i32 = v; }
}

/* Read argc i32 values (little-endian) from the caller's memory. */
static int read_args(uint32_t arg_addr, int argc, wasm_val* out) {
    for (int i = 0; i < argc; i++) {
        uint8_t buf[4] = {0};
        size_t got = 0;
        if (g_state.cfg.mem_read(g_state.cfg.mem_user, arg_addr + (uint32_t)(i * 4),
                                 buf, 4, &got) != 0 || got != 4) return -1;
        out[i].t = WT_I32;
        out[i].v.i32 = (int32_t)((uint32_t)buf[0] | ((uint32_t)buf[1] << 8)
                       | ((uint32_t)buf[2] << 16) | ((uint32_t)buf[3] << 24));
    }
    return 0;
}

/* Call mod.fn with argc i32s read from arg_addr. Argument i is the
 * address of a NUL-terminated string in the caller's memory when bit i
 * of str_mask is set: the string is copied into the callee's memory (on
 * the callee's core, just before the call) and the callee gets its
 * address there. Returns the callee's value, -1 on failure; host_call_ok
 * tells a failed call from one that returned -1. */
static int32_t do_call(const char* mod_name, const char* fn_name,
                       uint32_t arg_addr, int argc, uint32_t str_mask) {
    if (argc < 0 || argc > MAX_ARGS) argc = 0;
    wasm_val call_args[MAX_ARGS];
    if (read_args(arg_addr, argc, call_args) != 0 || !g_dispatch_kernel) {
        g_last_rc[kernel_core_id()] = K_ERR_BAD_ARGS;
        return -1;
    }
    str_args strs;          /* 4 KB on the stack: the call may wait for another core */
    strs.n = 0;
    strs.failed = 0;
    strs.target = mod_name;
    for (int i = 0; str_mask && i < argc; i++) {
        if (!(str_mask & (1u << i))) continue;
        if (!g_state.cfg.bridge_str) { g_last_rc[kernel_core_id()] = K_ERR_BAD_ARGS; return -1; }
        uint8_t* str = strs.bytes[strs.n];
        uint32_t slen = 0, v = (uint32_t)call_args[i].v.i32;
        while (slen < sizeof(strs.bytes[0]) - 1) {
            uint8_t b = 0;
            size_t g2 = 0;
            if (g_state.cfg.mem_read(g_state.cfg.mem_user, v + slen, &b, 1, &g2) != 0
                || g2 != 1) break;
            str[slen++] = b;
            if (b == 0) break;
        }
        if (slen == 0 || str[slen - 1] != 0) str[slen++] = 0;
        strs.arg[strs.n] = i;
        strs.len[strs.n] = slen;
        strs.n++;
    }
    wasm_val callee_ret = {0};
    callee_ret.t = WT_I32;
    int rc = kernel_call_prep(g_dispatch_kernel, mod_name, fn_name, call_args, argc,
                              &callee_ret, strs.n ? strs_prep : NULL, &strs);
    g_last_rc[kernel_core_id()] = rc;
    return (rc == K_OK && !strs.failed) ? callee_ret.v.i32 : -1;
}

/* ─── Calls by function name only ─────────────────────────────────────
 * The caller names the function; the kernel says which module provides
 * it. Lookups are kept here, keyed by the function's name, and dropped
 * when the kernel's generation changes (a module came or went). A name
 * that two modules provide is refused, and said once on serial. */
#define PCACHE 128
typedef struct {
    char     fn[64];
    char     mod[64];
    int      n;            /* modules that provide fn */
    uint32_t gen;          /* kernel generation + 1; 0 empty */
    int      reported;     /* the ambiguity was said on serial */
} provider_entry;
static provider_entry g_pc[PCACHE];

/* 1 with the provider's name in mod, or 0 (none, or more than one). */
static int find_provider(const char* fn, char* mod, size_t max) {
    uint32_t h = 2166136261u;
    for (const char* p = fn; *p; p++) { h ^= (uint8_t)*p; h *= 16777619u; }
    kernel_lock();
    provider_entry* e = &g_pc[h & (PCACHE - 1)];
    uint32_t gen = kernel_generation(g_dispatch_kernel) + 1;
    if (e->gen != gen || strcmp(e->fn, fn) != 0) {
        if (strcmp(e->fn, fn) != 0) e->reported = 0;
        snprintf(e->fn, sizeof e->fn, "%s", fn);
        e->n = kernel_provider(g_dispatch_kernel, fn, e->mod, sizeof e->mod);
        e->gen = gen;
        if (e->n > 1 && !e->reported) {
            printf("[kernel] %d modules provide %s (%s, ...): calls by that name are refused\n",
                   e->n, fn, e->mod);
            e->reported = 1;
        }
    }
    int n = e->n;
    if (n == 1) snprintf(mod, max, "%s", e->mod);
    kernel_unlock();
    return n == 1;
}

/* host_call(fn_name_ptr, args_ptr, n_args, str_mask) -> i32
 * Calls the function fn wherever it is: the module that provides it is
 * found through the kernel. Bit i of str_mask set means args[i] is the
 * address of a NUL-terminated string to copy into the callee. */
static int hd_call_fn(void* user, const wasm_val* args, int n_args,
                      wasm_val* result) {
    (void)user;
    char mod_name[64], fn_name[64];
    int32_t out = -1;
    if (n_args == 4 && g_dispatch_kernel
        && read_cstring((uint32_t)args[0].v.i32, fn_name, sizeof fn_name) == 0) {
        if (find_provider(fn_name, mod_name, sizeof mod_name))
            out = do_call(mod_name, fn_name, (uint32_t)args[1].v.i32, args[2].v.i32,
                          (uint32_t)args[3].v.i32);
        else
            g_last_rc[kernel_core_id()] = K_ERR_NO_SUCH_FN;
    }
    ret_i32(result, out);
    return K_OK;
}

/* A call whose result is not needed (the desktop's set_pos/set_size/
 * tick of an app). If the module runs on another core the call is queued
 * there and this returns without waiting for it; what the module drew in
 * its last finished posted call is drawn now, here (see host_draw).
 * Returns 0, or -1 if the call (or an earlier posted one) failed;
 * host_call_ok says the same. */
#define POST_WAIT_MS 4
static int32_t do_post(const char* mod_name, const char* fn_name,
                       uint32_t arg_addr, int argc) {
    if (argc < 0 || argc > MAX_ARGS) argc = 0;
    wasm_val call_args[MAX_ARGS];
    if (read_args(arg_addr, argc, call_args) != 0 || !g_dispatch_kernel) {
        g_last_rc[kernel_core_id()] = K_ERR_BAD_ARGS;
        return -1;
    }
    int rc = kernel_post(g_dispatch_kernel, mod_name, fn_name,
                         call_args, argc, POST_WAIT_MS);
    g_last_rc[kernel_core_id()] = rc;
    if (g_state.cfg.after_post) g_state.cfg.after_post(mod_name);
    return rc == K_OK ? 0 : -1;
}

/* host_post(fn_name_ptr, args_ptr, n_args) -> i32
 * A posted call (see do_post) of the function fn, wherever it is. */
static int hd_post_fn(void* user, const wasm_val* args, int n_args,
                      wasm_val* result) {
    (void)user;
    char mod_name[64], fn_name[64];
    int32_t out = -1;
    if (n_args == 3 && g_dispatch_kernel
        && read_cstring((uint32_t)args[0].v.i32, fn_name, sizeof fn_name) == 0) {
        if (find_provider(fn_name, mod_name, sizeof mod_name))
            out = do_post(mod_name, fn_name, (uint32_t)args[1].v.i32, args[2].v.i32);
        else
            g_last_rc[kernel_core_id()] = K_ERR_NO_SUCH_FN;
    }
    ret_i32(result, out);
    return K_OK;
}

/* host_providers(fn_name_ptr) -> i32
 * How many modules provide the function fn: 0 none, 1 (a call by that
 * name reaches it), or more (a call by that name is refused). Lets a
 * module that reads a line the user typed tell a function's name from
 * an argument. */
static int hd_providers(void* user, const wasm_val* args, int n_args,
                        wasm_val* result) {
    (void)user;
    char fn_name[64];
    int32_t n = 0;
    if (n_args == 1 && g_dispatch_kernel
        && read_cstring((uint32_t)args[0].v.i32, fn_name, sizeof fn_name) == 0 && fn_name[0])
        n = kernel_provider(g_dispatch_kernel, fn_name, NULL, 0);
    ret_i32(result, n);
    return K_OK;
}


int host_dispatch_register(kernel_t* k, const char* module_name,
                           const host_dispatch_config* cfg) {
    if (!k || !module_name || !cfg) return K_ERR_BAD_ARGS;
    g_state.cfg = *cfg;
    g_dispatch_kernel = k;

    int rc = kernel_register_module(k, module_name, MODULE_DRIVER_INPROC, NULL);
    if (rc != K_OK) return rc;

    wasm_type p4[4] = { WT_I32, WT_I32, WT_I32, WT_I32 };
    rc = kernel_register_function(k, module_name, "host_call",
                                  p4, 4, WT_I32, hd_call_fn, 0, NULL);
    if (rc != K_OK) goto fail;

    wasm_type p3[3] = { WT_I32, WT_I32, WT_I32 };
    rc = kernel_register_function(k, module_name, "host_post",
                                  p3, 3, WT_I32, hd_post_fn, 0, NULL);
    if (rc != K_OK) goto fail;

    rc = kernel_register_function(k, module_name, "host_call_ok",
                                  NULL, 0, WT_I32, hd_call_ok, 0, NULL);
    if (rc != K_OK) goto fail;

    rc = kernel_register_function(k, module_name, "host_providers",
                                  p3, 1, WT_I32, hd_providers, 0, NULL);
    if (rc != K_OK) goto fail;

    rc = kernel_mark_ready(k, module_name);
    if (rc != K_OK) goto fail;
    /* These functions only pass a call on: the kernel counts and clamps
     * the call passed on, for the same caller, not these. */
    kernel_set_relay(k, module_name);
    return K_OK;

fail:
    kernel_unregister_module(k, module_name);
    return rc;
}

void host_dispatch_shutdown(kernel_t* k, const char* module_name) {
    if (!k || !module_name) return;
    kernel_unregister_module(k, module_name);
    g_dispatch_kernel = NULL;
}
