/* host_sys.c — console key events with escape-sequence decoding.
 *
 * Keys that have no character arrive as these codes (the USB keyboard
 * gives the same, see init/kernel_main.c):
 *   1 Up  2 Down  3 Right  4 Left  27 Esc
 *   256 Home  257 End  258 Page Up  259 Page Down
 *   260 Shift-Left  261 Shift-Right
 * From the serial console: ESC [ A..D (or ESC O A..D), ESC [ H / ESC [ F
 * (or ESC O H / F, ESC [ 1 ~ / 7 ~, ESC [ 4 ~ / 8 ~), ESC [ 5 ~, ESC [ 6 ~,
 * ESC [ 1 ; 2 D and ESC [ 1 ; 2 C. Bytes from the console are 0-255. */
#include "host_sys.h"
#include <stddef.h>

static host_sys_config g_cfg;
static int     g_esc;        /* 0 none, 1 saw ESC, 2 saw ESC [ */
static int     g_esc_p[2];   /* the numbers of ESC [ n ; m, and how many */
static int     g_esc_np;
static int32_t g_esc_ms;     /* when the ESC arrived */
static int     g_peek = -1;  /* decoded key waiting to be read */

#define ESC_TIMEOUT_MS 250

/* Pull bytes from the console and decode at most one key. */
static int decode(void) {
    if (!g_cfg.getc) return -1;
    for (;;) {
        int c = g_cfg.getc();
        if (c < 0) {
            /* A lone ESC is reported once no follow-up byte arrives. */
            if (g_esc && g_cfg.now_ms &&
                g_cfg.now_ms() - g_esc_ms > ESC_TIMEOUT_MS) {
                int lone = g_esc == 1;
                g_esc = 0;
                if (lone) return 27;    /* an unfinished sequence is dropped */
            }
            return -1;
        }
        if (g_esc == 1) {
            if (c == '[' || c == 'O') { g_esc = 2; g_esc_np = 0; g_esc_p[0] = g_esc_p[1] = 0; continue; }
            g_esc = 0;
            if (c == 27) { g_esc = 1; g_esc_ms = g_cfg.now_ms ? g_cfg.now_ms() : 0; }
            return 27;
        }
        if (g_esc == 2) {
            g_esc_ms = g_cfg.now_ms ? g_cfg.now_ms() : 0;
            if (c >= '0' && c <= '9') {
                if (g_esc_np == 0) g_esc_np = 1;
                if (g_esc_p[g_esc_np - 1] < 1000)
                    g_esc_p[g_esc_np - 1] = g_esc_p[g_esc_np - 1] * 10 + (c - '0');
                continue;
            }
            if (c == ';') { g_esc_np = 2; continue; }
            g_esc = 0;
            int shift = g_esc_np == 2 && g_esc_p[1] == 2;
            switch (c) {
                case 'A': return 1;
                case 'B': return 2;
                case 'C': return shift ? 261 : 3;
                case 'D': return shift ? 260 : 4;
                case 'H': return 256;
                case 'F': return 257;
                case '~':
                    switch (g_esc_p[0]) {
                        case 1: case 7: return 256;
                        case 4: case 8: return 257;
                        case 5: return 258;
                        case 6: return 259;
                        case 3: return 262;          /* Delete */
                    }
                    continue;
                default:  continue;   /* unknown sequence: drop it */
            }
        }
        if (c == 27) {
            g_esc = 1;
            g_esc_ms = g_cfg.now_ms ? g_cfg.now_ms() : 0;
            continue;
        }
        return c < 256 ? c & 0xff : c;   /* the USB keyboard gives 256 and up */
    }
}

int host_sys_key_pending(void) {
    if (g_peek < 0) g_peek = decode();
    return g_peek >= 0 || g_esc != 0;
}

static int hs_key_poll(void* user, const wasm_val* args, int n_args,
                       wasm_val* result) {
    (void)user; (void)args; (void)n_args;
    int k = g_peek;
    g_peek = -1;
    if (k < 0) k = decode();
    if (result) { result->t = WT_I32; result->v.i32 = k; }
    return K_OK;
}

int host_sys_register(kernel_t* k, const char* module_name,
                      const host_sys_config* cfg) {
    if (!k || !module_name || !cfg) return K_ERR_BAD_ARGS;
    g_cfg = *cfg;
    int rc = kernel_register_module(k, module_name, MODULE_DRIVER_INPROC, NULL);
    if (rc != K_OK) return rc;
    rc = kernel_register_function(k, module_name, "host_key_poll",
                                  NULL, 0, WT_I32, hs_key_poll, 0, NULL);
    if (rc != K_OK) { kernel_unregister_module(k, module_name); return rc; }
    return kernel_mark_ready(k, module_name);
}
