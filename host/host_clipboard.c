/* host_clipboard.c — clipboard host-function driver. */

#include "host_clipboard.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef HOST_CLIPBOARD_USE_XCLIP
#include <unistd.h>
#include <sys/wait.h>
#endif

/* ─── State ────────────────────────────────────────────────────────── */

typedef struct hc_state {
    char*                  module_name;
    host_clipboard_config  cfg;
    /* Backing buffer: used directly by MEMORY backend; used as a
     * cache for FILE/XCLIP backends between read/write calls. */
    uint8_t*               buf;
    size_t                 len;
    size_t                 cap;
    struct hc_state*       next;
} hc_state;

static hc_state* g_states = NULL;

static hc_state* find_state(const char* nm) {
    if (!nm) return NULL;
    for (hc_state* s = g_states; s; s = s->next)
        if (!strcmp(s->module_name, nm)) return s;
    return NULL;
}

/* Reserve capacity in the state's buffer. */
static int ensure_cap(hc_state* s, size_t want) {
    if (s->cap >= want) return 0;
    size_t new_cap = s->cap ? s->cap * 2 : 256;
    while (new_cap < want) new_cap *= 2;
    if (new_cap > s->cfg.max_bytes) new_cap = s->cfg.max_bytes;
    if (new_cap < want) return -1;
    uint8_t* nb = realloc(s->buf, new_cap);
    if (!nb) return -1;
    s->buf = nb; s->cap = new_cap;
    return 0;
}

/* ─── Backend availability ────────────────────────────────────────── */

int host_clipboard_backend_available(host_clipboard_backend b) {
    switch (b) {
        case HOST_CLIPBOARD_BACKEND_MEMORY: return 1;
        case HOST_CLIPBOARD_BACKEND_FILE:   return 1;
        case HOST_CLIPBOARD_BACKEND_NULL:   return 1;
#ifdef HOST_CLIPBOARD_USE_XCLIP
        case HOST_CLIPBOARD_BACKEND_XCLIP:  return 1;
#else
        case HOST_CLIPBOARD_BACKEND_XCLIP:  return 0;
#endif
        default: return 0;
    }
}
const char* host_clipboard_backend_name(host_clipboard_backend b) {
    switch (b) {
        case HOST_CLIPBOARD_BACKEND_MEMORY: return "memory";
        case HOST_CLIPBOARD_BACKEND_FILE:   return "file";
        case HOST_CLIPBOARD_BACKEND_XCLIP:  return "xclip";
        case HOST_CLIPBOARD_BACKEND_NULL:   return "null";
        default: return "unknown";
    }
}

/* ─── FILE backend helpers ────────────────────────────────────────── */

static int file_write_all(const char* path, const uint8_t* buf, size_t len) {
    FILE* fp = fopen(path, "wb");
    if (!fp) return -1;
    int rc = 0;
    if (len > 0 && fwrite(buf, 1, len, fp) != len) rc = -1;
    if (fclose(fp) != 0) rc = -1;
    return rc;
}

static int file_read_all(const char* path, uint8_t** out, size_t* out_len) {
    FILE* fp = fopen(path, "rb");
    if (!fp) { *out = NULL; *out_len = 0; return 0; }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    if (sz < 0) { fclose(fp); return -1; }
    fseek(fp, 0, SEEK_SET);
    uint8_t* buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(fp); return -1; }
    size_t got = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    buf[got] = 0;
    *out = buf; *out_len = got;
    return 0;
}

/* ─── XCLIP backend helpers ──────────────────────────────────────── */

#ifdef HOST_CLIPBOARD_USE_XCLIP
static int xclip_write(const uint8_t* buf, size_t len) {
    int pipefd[2];
    if (pipe(pipefd) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) { close(pipefd[0]); close(pipefd[1]); return -1; }
    if (pid == 0) {
        /* child */
        dup2(pipefd[0], STDIN_FILENO);
        close(pipefd[0]); close(pipefd[1]);
        execlp("xclip", "xclip", "-selection", "clipboard", "-i", (char*)NULL);
        _exit(127);
    }
    close(pipefd[0]);
    ssize_t w = 0;
    while ((size_t)w < len) {
        ssize_t n = write(pipefd[1], buf + w, len - w);
        if (n < 0) break;
        w += n;
    }
    close(pipefd[1]);
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : -1;
}

static int xclip_read(uint8_t** out, size_t* out_len) {
    int pipefd[2];
    if (pipe(pipefd) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) { close(pipefd[0]); close(pipefd[1]); return -1; }
    if (pid == 0) {
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[0]); close(pipefd[1]);
        execlp("xclip", "xclip", "-selection", "clipboard", "-o", (char*)NULL);
        _exit(127);
    }
    close(pipefd[1]);
    size_t cap = 4096, len = 0;
    uint8_t* buf = malloc(cap);
    if (!buf) { close(pipefd[0]); return -1; }
    ssize_t n;
    while ((n = read(pipefd[0], buf + len, cap - len)) > 0) {
        len += (size_t)n;
        if (len == cap) {
            cap *= 2;
            uint8_t* nb = realloc(buf, cap);
            if (!nb) { free(buf); close(pipefd[0]); return -1; }
            buf = nb;
        }
    }
    close(pipefd[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    *out = buf; *out_len = len;
    return 0;
}
#endif

/* ─── Contents mutation (used by all write paths) ────────────────── */

static int set_contents(hc_state* s, const uint8_t* src, size_t len) {
    if (len > s->cfg.max_bytes) len = s->cfg.max_bytes;
    /* Reserve len+1 for a trailing NUL sentinel — but don't require it
     * if max_bytes is so small we'd fail. In that case live with no
     * trailing NUL. */
    size_t want = len + 1;
    int nul_ok = 1;
    if (ensure_cap(s, want) != 0) {
        want = len;
        nul_ok = 0;
        if (ensure_cap(s, want) != 0) return -1;
    }
    if (len > 0) memcpy(s->buf, src, len);
    s->len = len;
    if (s->buf && nul_ok) s->buf[len] = 0;

    /* Also push to backend store for persistent/external backends. */
    if (s->cfg.backend == HOST_CLIPBOARD_BACKEND_FILE && s->cfg.path) {
        file_write_all(s->cfg.path, s->buf, s->len);
    }
#ifdef HOST_CLIPBOARD_USE_XCLIP
    if (s->cfg.backend == HOST_CLIPBOARD_BACKEND_XCLIP) {
        xclip_write(s->buf, s->len);
    }
#endif
    return 0;
}

/* Refresh the cache from the backend store (so reads see external
 * changes). For MEMORY backend this is a no-op. */
static void refresh_from_backend(hc_state* s) {
    if (s->cfg.backend == HOST_CLIPBOARD_BACKEND_FILE && s->cfg.path) {
        uint8_t* buf = NULL;
        size_t n = 0;
        if (file_read_all(s->cfg.path, &buf, &n) == 0) {
            if (n > s->cfg.max_bytes) n = s->cfg.max_bytes;
            size_t want = n + 1;
            int nul_ok = 1;
            if (ensure_cap(s, want) != 0) {
                want = n; nul_ok = 0;
                if (ensure_cap(s, want) != 0) { free(buf); s->len = 0; return; }
            }
            if (n > 0) memcpy(s->buf, buf, n);
            s->len = n;
            if (s->buf && nul_ok) s->buf[n] = 0;
            free(buf);
        } else {
            s->len = 0;
        }
    }
#ifdef HOST_CLIPBOARD_USE_XCLIP
    if (s->cfg.backend == HOST_CLIPBOARD_BACKEND_XCLIP) {
        uint8_t* buf = NULL;
        size_t n = 0;
        if (xclip_read(&buf, &n) == 0) {
            if (n > s->cfg.max_bytes) n = s->cfg.max_bytes;
            size_t want = n + 1;
            int nul_ok = 1;
            if (ensure_cap(s, want) != 0) {
                want = n; nul_ok = 0;
                if (ensure_cap(s, want) != 0) { free(buf); return; }
            }
            if (n > 0) memcpy(s->buf, buf, n);
            s->len = n;
            if (s->buf && nul_ok) s->buf[n] = 0;
            free(buf);
        }
    }
#endif
}

/* ─── Native function adapters ────────────────────────────────────── */

static int c_write(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hc_state* s = (hc_state*)user;
    if (n_args != 2) return K_ERR_BAD_ARGS;
    if (s->cfg.backend == HOST_CLIPBOARD_BACKEND_NULL) return K_OK;
    if (!s->cfg.mem_read) return K_OK;

    uint32_t addr = (uint32_t)args[0].v.i32;
    int32_t  len_i = args[1].v.i32;
    if (len_i < 0) return K_OK;
    uint32_t len = (uint32_t)len_i;
    if (len > s->cfg.max_bytes) len = s->cfg.max_bytes;

    if (len == 0) { set_contents(s, NULL, 0); return K_OK; }

    uint8_t* tmp = malloc(len);
    if (!tmp) return K_ERR_OOM;
    size_t got = 0;
    if (s->cfg.mem_read(s->cfg.mem_user, addr, tmp, len, &got) != 0) {
        free(tmp);
        return K_OK;
    }
    set_contents(s, tmp, got);
    free(tmp);
    return K_OK;
}

static int c_read(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    hc_state* s = (hc_state*)user;
    if (n_args != 2) return K_ERR_BAD_ARGS;
    if (!result) return K_ERR_BAD_ARGS;
    result->t = WT_I32;
    result->v.i32 = 0;

    if (s->cfg.backend == HOST_CLIPBOARD_BACKEND_NULL) return K_OK;

    refresh_from_backend(s);

    uint32_t addr = (uint32_t)args[0].v.i32;
    int32_t  max_i = args[1].v.i32;
    if (max_i <= 0 || !s->cfg.mem_write) return K_OK;

    size_t n = s->len < (size_t)max_i ? s->len : (size_t)max_i;
    if (n > 0) {
        if (s->cfg.mem_write(s->cfg.mem_user, addr, s->buf, n) != 0)
            return K_OK;
    }
    result->v.i32 = (int32_t)n;
    return K_OK;
}

static int c_len(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)args;
    hc_state* s = (hc_state*)user;
    if (n_args != 0) return K_ERR_BAD_ARGS;
    if (!result) return K_ERR_BAD_ARGS;
    result->t = WT_I32;
    result->v.i32 = 0;

    if (s->cfg.backend == HOST_CLIPBOARD_BACKEND_NULL) return K_OK;

    refresh_from_backend(s);
    result->v.i32 = (int32_t)s->len;
    return K_OK;
}

static int c_clear(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result; (void)args;
    hc_state* s = (hc_state*)user;
    if (n_args != 0) return K_ERR_BAD_ARGS;
    if (s->cfg.backend == HOST_CLIPBOARD_BACKEND_NULL) return K_OK;
    set_contents(s, NULL, 0);
    return K_OK;
}

/* ─── Registration ────────────────────────────────────────────────── */

int host_clipboard_register(kernel_t* k, const char* module_name,
                            const host_clipboard_config* cfg) {
    if (!k || !module_name || !cfg) return K_ERR_BAD_ARGS;
    if (find_state(module_name)) return K_ERR_DUPLICATE;

    hc_state* s = calloc(1, sizeof(hc_state));
    if (!s) return K_ERR_OOM;
    s->module_name = strdup(module_name);
    if (!s->module_name) { free(s); return K_ERR_OOM; }
    s->cfg = *cfg;
    if (s->cfg.max_bytes == 0) s->cfg.max_bytes = 1024 * 1024;

    if (cfg->backend == HOST_CLIPBOARD_BACKEND_FILE && !cfg->path) {
        free(s->module_name); free(s);
        return K_ERR_BAD_ARGS;
    }

    int rc = kernel_register_module(k, module_name, MODULE_DRIVER_INPROC, NULL);
    if (rc != K_OK) goto fail;

    wasm_type p2[2] = { WT_I32, WT_I32 };

    rc = kernel_register_function(k, module_name, "host_clip_write",
                                  p2, 2, WT_VOID, c_write, 0, s);
    if (rc != K_OK) goto fail_kernel;
    rc = kernel_register_function(k, module_name, "host_clip_read",
                                  p2, 2, WT_I32, c_read, 0, s);
    if (rc != K_OK) goto fail_kernel;
    rc = kernel_register_function(k, module_name, "host_clip_len",
                                  NULL, 0, WT_I32, c_len, 0, s);
    if (rc != K_OK) goto fail_kernel;
    rc = kernel_register_function(k, module_name, "host_clip_clear",
                                  NULL, 0, WT_VOID, c_clear, 0, s);
    if (rc != K_OK) goto fail_kernel;

    rc = kernel_mark_ready(k, module_name);
    if (rc != K_OK) goto fail_kernel;

    s->next = g_states;
    g_states = s;
    return K_OK;

fail_kernel:
    kernel_unregister_module(k, module_name);
fail:
    free(s->buf);
    free(s->module_name);
    free(s);
    return rc;
}

int host_clipboard_reconfigure(const char* module_name,
                               const host_clipboard_config* cfg) {
    if (!module_name || !cfg) return K_ERR_BAD_ARGS;
    hc_state* s = find_state(module_name);
    if (!s) return K_ERR_NO_SUCH_MODULE;
    s->cfg.mem_read  = cfg->mem_read;
    s->cfg.mem_write = cfg->mem_write;
    s->cfg.mem_user  = cfg->mem_user;
    if (cfg->max_bytes) s->cfg.max_bytes = cfg->max_bytes;
    return K_OK;
}

void host_clipboard_shutdown(kernel_t* k, const char* module_name) {
    if (!module_name) return;
    hc_state** pp = &g_states;
    while (*pp) {
        if (!strcmp((*pp)->module_name, module_name)) {
            hc_state* dead = *pp;
            *pp = dead->next;
            if (k) kernel_unregister_module(k, module_name);
            free(dead->buf);
            free(dead->module_name);
            free(dead);
            return;
        }
        pp = &(*pp)->next;
    }
}

int host_clipboard_size(const char* module_name) {
    hc_state* s = find_state(module_name);
    return s ? (int)s->len : -1;
}
const uint8_t* host_clipboard_data(const char* module_name) {
    hc_state* s = find_state(module_name);
    return s ? s->buf : NULL;
}

/* ─── Embedded NB `clip` module ──────────────────────────────────── */

const char host_clipboard_nb_source[] =
    "// name: clip\n"
    "// version: 1\n"
    "// category: system\n"
    "// description: clipboard read write via byte buffer\n"
    "// public: clip_push clip_copy clip_paste clip_len clip_read clip_clear clip_init\n"
    "// memory: 1\n"
    "// host:\n"
    "// extern void host_clip_write(i32, i32)\n"
    "// extern i32 host_clip_read(i32, i32)\n"
    "// extern i32 host_clip_len()\n"
    "// extern void host_clip_clear()\n"
    "\n"
    "// Memory layout: 0=write_cursor, 4=read_len, 64=write buffer (1024 bytes),\n"
    "//                2048=read buffer (1024 bytes)\n"
    "\n"
    "export func clip_init\n"
    "  push 0\n  push 0\n  store\n"
    "  push 4\n  push 0\n  store\n"
    "end\n"
    "\n"
    "export func clip_push\n"
    "  param b\n  local wc\n"
    "  push 0\n  load\n  set wc\n"
    "  get wc\n  push 1024\n  ge\n"
    "  if\n    return\n  end\n"
    "  push 64\n  get wc\n  add\n  get b\n  store8\n"
    "  push 0\n  get wc\n  push 1\n  add\n  store\n"
    "end\n"
    "\n"
    "export func clip_copy\n"
    "  push 0\n  load\n  eqz\n"
    "  if\n    return\n  end\n"
    "  push 64\n  push 0\n  load\n  call host_clip_write\n"
    "  push 0\n  push 0\n  store\n"
    "end\n"
    "\n"
    "export func clip_paste\n"
    "  local n\n"
    "  push 2048\n  push 1024\n  call host_clip_read\n"
    "  set n\n"
    "  push 4\n  get n\n  store\n"
    "end\n"
    "\n"
    "export func clip_len -> i32\n"
    "  call host_clip_len\n"
    "end\n"
    "\n"
    "export func clip_read -> i32\n"
    "  param idx\n"
    "  get idx\n  push 1024\n  ge\n"
    "  if\n    push 0\n    return\n  end\n"
    "  push 2048\n  get idx\n  add\n  load8\n"
    "end\n"
    "\n"
    "export func clip_clear\n"
    "  call host_clip_clear\n"
    "  push 0\n  push 0\n  store\n"
    "  push 4\n  push 0\n  store\n"
    "end\n";
