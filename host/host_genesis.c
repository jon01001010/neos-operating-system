/* host_genesis.c — load genesis NB modules by name. */

#include "host_genesis.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct hg_state {
    char*                module_name;
    host_genesis_config  cfg;
    struct hg_state*     next;
} hg_state;

static hg_state* g_states = NULL;

#define HG_NAME_MAX 48

/* Read a NUL-terminated short name from caller memory. */
static int read_name(hg_state* s, uint32_t addr, char* name_out) {
    if (!s->cfg.mem_read) return -1;
    uint8_t buf[HG_NAME_MAX];
    size_t got = 0;
    int rc = s->cfg.mem_read(s->cfg.mem_user, addr, buf,
                             sizeof(buf) - 1, &got);
    if (rc != 0) return -1;
    if (got >= sizeof(buf)) got = sizeof(buf) - 1;
    memcpy(name_out, buf, got);
    name_out[got] = 0;
    return 0;
}

/* host_load_genesis(name_addr) -> i32 */
static int hg_load(void* user, const wasm_val* args, int n_args,
                   wasm_val* result) {
    if (n_args != 1 || args[0].t != WT_I32) return K_ERR_BAD_ARGS;
    hg_state* s = (hg_state*)user;
    char short_name[HG_NAME_MAX];
    int rc = read_name(s, (uint32_t)args[0].v.i32, short_name);
    if (rc != 0 || !short_name[0]) {
        if (result) { result->t = WT_I32; result->v.i32 = -2; }
        return K_OK;
    }
    /* Modules are files on the card. Pick up any that are not loaded
     * yet, then report whether the one asked for is now registered. */
    shell_rescan_card(s->cfg.sh);
    if (kernel_get_state(shell_kernel(s->cfg.sh), short_name) == MS_DEAD) {
        if (result) { result->t = WT_I32; result->v.i32 = -1; }
        return K_OK;
    }
    if (result) { result->t = WT_I32; result->v.i32 = 0; }
    return K_OK;
}

int host_genesis_register(kernel_t* k, const char* module_name,
                          const host_genesis_config* cfg) {
    if (!k || !module_name || !cfg || !cfg->sh) return K_ERR_BAD_ARGS;

    hg_state* s = calloc(1, sizeof(hg_state));
    if (!s) return K_ERR_OOM;
    s->module_name = strdup(module_name);
    s->cfg = *cfg;

    int rc = kernel_register_module(k, module_name, MODULE_DRIVER_INPROC, NULL);
    if (rc != K_OK) goto fail;

    wasm_type i32 = WT_I32;
    rc = kernel_register_function(k, module_name, "host_load_genesis",
                                  &i32, 1, WT_I32, hg_load, 0, s);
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

void host_genesis_shutdown(kernel_t* k, const char* module_name) {
    if (!module_name) return;
    hg_state** pp = &g_states;
    while (*pp) {
        if (!strcmp((*pp)->module_name, module_name)) {
            hg_state* dead = *pp;
            *pp = dead->next;
            if (k) kernel_unregister_module(k, module_name);
            free(dead->module_name);
            free(dead);
            return;
        }
        pp = &(*pp)->next;
    }
}
