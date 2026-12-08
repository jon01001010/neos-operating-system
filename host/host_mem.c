/* host_mem.c — host_mem_request: per-runtime bump allocator. */

#include "host_mem.h"
#include "kernel.h"
#include "nb_runtime.h"
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

/* The calling module's runtime, one per core (see shell_host.c). */
#define g_primary_rt (*(nb_runtime**)kernel_ctx_slot())

typedef struct {
    nb_runtime* rt;
    uint32_t    hwm;
    uint32_t    base;
} hwm_entry;

#define HWM_MAX 256
static hwm_entry g_hwms[HWM_MAX];
static int g_n_hwms = 0;

#define HWM_BASE 8192

static hwm_entry* hwm_find_or_create(nb_runtime* rt) {
    for (int i = 0; i < g_n_hwms; i++) {
        if (g_hwms[i].rt == rt) return &g_hwms[i];
    }
    if (g_n_hwms >= HWM_MAX) return NULL;
    g_hwms[g_n_hwms].rt = rt;
    g_hwms[g_n_hwms].hwm = HWM_BASE;
    g_hwms[g_n_hwms].base = HWM_BASE;
    return &g_hwms[g_n_hwms++];
}

/* host_mem_request(size) -> i32 */
static int hm_request(void* user, const wasm_val* args, int n_args,
                      wasm_val* result) {
    (void)user; (void)n_args;
    int32_t size = args[0].v.i32;
    int32_t ret = -1;
    if (size > 0 && g_primary_rt) {
        int32_t rounded = (size + 63) & ~63;
        hwm_entry* h = hwm_find_or_create(g_primary_rt);
        if (h) {
            size_t mem_size = nb_runtime_mem_size(g_primary_rt);
            if (h->hwm + rounded <= mem_size) {
                ret = (int32_t)h->hwm;
                h->hwm += rounded;
            }
        }
    }
    if (result) {
        result->t = WT_I32;
        result->v.i32 = ret;
    }
    return K_OK;
}

/* host_mem_reset() */
static int hm_reset(void* user, const wasm_val* args, int n_args,
                    wasm_val* result) {
    (void)user; (void)args; (void)n_args; (void)result;
    if (g_primary_rt) {
        hwm_entry* h = hwm_find_or_create(g_primary_rt);
        if (h) h->hwm = h->base;
    }
    return K_OK;
}

int host_mem_register(kernel_t* k, const char* module_name) {
    if (!k || !module_name) return K_ERR_BAD_ARGS;
    int rc = kernel_register_module(k, module_name, MODULE_DRIVER_INPROC, NULL);
    if (rc != K_OK) return rc;

    wasm_type p1[1] = { WT_I32 };

    rc = kernel_register_function(k, module_name, "host_mem_request",
                                  p1, 1, WT_I32, hm_request, 0, NULL);
    if (rc != K_OK) goto fail;

    rc = kernel_register_function(k, module_name, "host_mem_reset",
                                  NULL, 0, WT_VOID, hm_reset, 0, NULL);
    if (rc != K_OK) goto fail;

    rc = kernel_mark_ready(k, module_name);
    if (rc != K_OK) goto fail;
    return K_OK;

fail:
    kernel_unregister_module(k, module_name);
    return rc;
}

void host_mem_shutdown(kernel_t* k, const char* module_name) {
    if (!k || !module_name) return;
    kernel_unregister_module(k, module_name);
    g_n_hwms = 0;
}
