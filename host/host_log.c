/* host_log.c — native logging functions for the kernel. */

#include "host_log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ─── State (one entry per registered module) ─────────────────────────── */

typedef struct hl_state {
    char*           module_name;   /* owned */
    host_log_config cfg;
    struct hl_state* next;
} hl_state;

static hl_state* g_states = NULL;

static hl_state* find_state(const char* module_name) {
    if (!module_name) return NULL;
    for (hl_state* s = g_states; s; s = s->next)
        if (!strcmp(s->module_name, module_name)) return s;
    return NULL;
}

/* ─── Output helpers ──────────────────────────────────────────────────── */

static void emit_line(const hl_state* s, const char* line) {
    switch (s->cfg.sink) {
        case HOST_LOG_STDOUT: fputs(line, stdout); fputc('\n', stdout); break;
        case HOST_LOG_STDERR: fputs(line, stderr); fputc('\n', stderr); break;
        case HOST_LOG_FILE:
            if (s->cfg.file) {
                fputs(line, (FILE*)s->cfg.file);
                fputc('\n', (FILE*)s->cfg.file);
            }
            break;
        case HOST_LOG_CB:
            if (s->cfg.cb) s->cfg.cb(s->cfg.cb_user, line);
            break;
        case HOST_LOG_NULL:
            break;
    }
}

/* If a ringbuffer module is configured, call <module>.log_write(level,
 * value, ts). Silently no-op if the module isn't registered or the
 * call fails — log writes must never themselves trap the host. */
static void ringbuf_record(const hl_state* s, int32_t level, int32_t value) {
    if (!s->cfg.ringbuf_module || !s->cfg.kernel) return;
    if (kernel_get_state(s->cfg.kernel, s->cfg.ringbuf_module) != MS_READY) return;
    wasm_val args[3];
    args[0].t = WT_I32; args[0].v.i32 = level;
    args[1].t = WT_I32; args[1].v.i32 = value;
    args[2].t = WT_I32;
    args[2].v.i32 = (int32_t)(time(NULL) & 0x7FFFFFFF);
    (void)kernel_call(s->cfg.kernel, s->cfg.ringbuf_module, "log_write",
                      args, 3, NULL);
}

/* ─── Native function implementations ─────────────────────────────────── */

/* host_print(i32) — print integer */
static int hl_print(void* user, const wasm_val* args, int n_args,
                    wasm_val* result) {
    (void)result;
    if (n_args != 1 || args[0].t != WT_I32) return K_ERR_BAD_ARGS;
    hl_state* s = (hl_state*)user;
    char buf[32];
    snprintf(buf, sizeof(buf), "%d", args[0].v.i32);
    emit_line(s, buf);
    ringbuf_record(s, 1 /* INFO */, args[0].v.i32);
    return K_OK;
}

/* host_printnum(i32) — alias */
static int hl_printnum(void* user, const wasm_val* args, int n_args,
                       wasm_val* result) {
    return hl_print(user, args, n_args, result);
}

/* host_print_str(i32) — print NUL-terminated string from app memory */
#define HL_STR_MAX 4096
static int hl_print_str(void* user, const wasm_val* args, int n_args,
                        wasm_val* result) {
    (void)result;
    if (n_args != 1 || args[0].t != WT_I32) return K_ERR_BAD_ARGS;
    hl_state* s = (hl_state*)user;
    uint32_t addr = (uint32_t)args[0].v.i32;

    if (s->cfg.mem_read) {
        uint8_t buf[HL_STR_MAX];
        size_t got = 0;
        int r = s->cfg.mem_read(s->cfg.mem_user, addr, buf,
                                sizeof(buf) - 1, &got);
        if (r != 0) {
            char fall[64];
            snprintf(fall, sizeof(fall), "<bad-addr=0x%x>", addr);
            emit_line(s, fall);
            return K_OK;
        }
        if (got >= sizeof(buf)) got = sizeof(buf) - 1;
        buf[got] = 0;
        emit_line(s, (const char*)buf);
        ringbuf_record(s, 1, (int32_t)addr);
    } else {
        char fall[64];
        snprintf(fall, sizeof(fall), "<addr=0x%x>", addr);
        emit_line(s, fall);
    }
    return K_OK;
}

/* ─── Registration ────────────────────────────────────────────────────── */

int host_log_register(kernel_t* k, const char* module_name,
                      const host_log_config* cfg) {
    if (!k || !module_name || !cfg) return K_ERR_BAD_ARGS;
    if (find_state(module_name)) return K_ERR_DUPLICATE;

    hl_state* s = calloc(1, sizeof(hl_state));
    if (!s) return K_ERR_OOM;
    s->module_name = strdup(module_name);
    if (!s->module_name) { free(s); return K_ERR_OOM; }
    s->cfg = *cfg;

    int rc = kernel_register_module(k, module_name,
                                    MODULE_DRIVER_INPROC, NULL);
    if (rc != K_OK) {
        free(s->module_name); free(s);
        return rc;
    }

    wasm_type i32 = WT_I32;

    /* host_print(i32) */
    rc = kernel_register_function(k, module_name, "host_print",
                                  &i32, 1, WT_VOID,
                                  hl_print, 0, s);
    if (rc != K_OK) goto fail;

    /* host_printnum(i32) — alias, separate registration */
    rc = kernel_register_function(k, module_name, "host_printnum",
                                  &i32, 1, WT_VOID,
                                  hl_printnum, 0, s);
    if (rc != K_OK) goto fail;

    /* host_print_str(i32) */
    rc = kernel_register_function(k, module_name, "host_print_str",
                                  &i32, 1, WT_VOID,
                                  hl_print_str, 0, s);
    if (rc != K_OK) goto fail;

    rc = kernel_mark_ready(k, module_name);
    if (rc != K_OK) goto fail;

    /* Add to state list */
    s->next = g_states;
    g_states = s;
    return K_OK;

fail:
    kernel_unregister_module(k, module_name);
    free(s->module_name);
    free(s);
    return rc;
}

int host_log_reconfigure(const char* module_name,
                         const host_log_config* cfg) {
    if (!module_name || !cfg) return K_ERR_BAD_ARGS;
    hl_state* s = find_state(module_name);
    if (!s) return K_ERR_NO_SUCH_MODULE;
    s->cfg = *cfg;
    return K_OK;
}

void host_log_shutdown(kernel_t* k, const char* module_name) {
    if (!module_name) return;
    /* Unlink from list */
    hl_state** pp = &g_states;
    while (*pp) {
        if (!strcmp((*pp)->module_name, module_name)) {
            hl_state* dead = *pp;
            *pp = dead->next;
            if (k) kernel_unregister_module(k, module_name);
            free(dead->module_name);
            free(dead);
            return;
        }
        pp = &(*pp)->next;
    }
}

/* ─── Embedded NB source for the ringbuffer log module ────────────────── */

const char host_log_nb_source[] =
    "// name: log\n"
    "// version: 1\n"
    "// category: system\n"
    "// description: structured logging with levels and ring buffer\n"
    "// public: log_write log_read log_count log_level log_clear log_reset\n"
    "// memory: 2\n"
    "\n"
    "const L_BASE 64\n"
    "const L_ENT 12\n"
    "const L_CAP 256\n"
    "\n"
    "export func log_init\n"
    "  push 0\n  push 0\n  store\n"
    "  push 4\n  push 0\n  store\n"
    "  push 8\n  push 0\n  store\n"
    "  push 12\n  push L_CAP\n  store\n"
    "end\n"
    "\n"
    "// log_write(level, value, timestamp)\n"
    "export func log_write\n"
    "  param lvl\n  param val\n  param ts\n"
    "  local head\n  local off\n"
    "  get lvl\n  push 8\n  load\n  lt\n"
    "  if\n    return\n  end\n"
    "  push 0\n  load\n  set head\n"
    "  push L_BASE\n  get head\n  push L_CAP\n  mod\n"
    "  push L_ENT\n  mul\n  add\n  set off\n"
    "  get off\n  get lvl\n  store\n"
    "  get off\n  push 4\n  add\n  get val\n  store\n"
    "  get off\n  push 8\n  add\n  get ts\n  store\n"
    "  push 0\n  get head\n  push 1\n  add\n  store\n"
    "  push 4\n  load\n  push L_CAP\n  lt\n"
    "  if\n"
    "    push 4\n  push 4\n  load\n  push 1\n  add\n  store\n"
    "  end\n"
    "end\n"
    "\n"
    "export func log_read -> i32\n"
    "  param idx\n  param field\n"
    "  local cnt\n  local real_idx\n  local off\n"
    "  push 4\n  load\n  set cnt\n"
    "  get idx\n  get cnt\n  ge\n"
    "  if\n    push 0\n    return\n  end\n"
    "  push 0\n  load\n  get cnt\n  sub\n  get idx\n  add\n"
    "  push L_CAP\n  mod\n  set real_idx\n"
    "  push L_BASE\n  get real_idx\n  push L_ENT\n  mul\n  add\n"
    "  get field\n  push 4\n  mul\n  add\n  load\n"
    "end\n"
    "\n"
    "export func log_count -> i32\n"
    "  push 4\n  load\n"
    "end\n"
    "\n"
    "export func log_level\n"
    "  param min\n  push 8\n  get min\n  store\n"
    "end\n"
    "\n"
    "export func log_clear\n"
    "  push 0\n  push 0\n  store\n"
    "  push 4\n  push 0\n  store\n"
    "end\n"
    "\n"
    "export func log_reset\n"
    "  call log_init\n"
    "end\n";
