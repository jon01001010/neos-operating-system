/* host_stubs.c — placeholder implementations of host primitives that
 * the last 8 genesis I/O modules need.
 *
 * These are no-op stubs that return reasonable defaults (-1, 0, etc.).
 * Their purpose is to let the modules LOAD; runtime calls will fail
 * gracefully. Real implementations belong in:
 *   - host_serial.c (Pi 3B has hardware UART, BSC0/1, SPI)
 *   - host_sound.c (Pi 3B PWM/PCM audio)
 *   - host_net.c   (no networking on stock Pi 3B; would need USB-Ethernet)
 *   - host_gfx.c   (already partially in host_draw.c)
 *   - host_gpu.c   (VideoCore IV; mailbox interface)
 *   - host_win.c   (multi-window WM IPC)
 *   - host_worker.c (preemptive scheduling; needs MMU contexts)
 *   - host_fetch.c (HTTP — needs net first)
 */

#include "kernel.h"
#include <stddef.h>
#include <stdint.h>

#define STUB_RET_I32(name, val)                                   \
    static int name(void* user, const wasm_val* args, int n_args, \
                    wasm_val* result) {                           \
        (void)user; (void)args; (void)n_args;                     \
        if (result) { result->t = WT_I32; result->v.i32 = (val); } \
        return K_OK;                                              \
    }

#define STUB_VOID(name)                                           \
    static int name(void* user, const wasm_val* args, int n_args, \
                    wasm_val* result) {                           \
        (void)user; (void)args; (void)n_args; (void)result;       \
        return K_OK;                                              \
    }

/* ─── host_fetch ─────────────────────────────────────────────────────── */
STUB_RET_I32(stub_fetch_get, -1)        /* fetch_get(url, dest) -> -1 */
STUB_RET_I32(stub_fetch_post, -1)
STUB_RET_I32(stub_fetch_done, 1)        /* fetch_done() -> 1 (no pending) */
STUB_RET_I32(stub_fetch_status, 0)
STUB_RET_I32(stub_fetch_len, 0)

/* ─── host_gfx ───────────────────────────────────────────────────────── */
STUB_VOID(stub_gfx_flush)               /* flush(buf, n) */
STUB_RET_I32(stub_gfx_load_sheet, -1)   /* load_sheet(addr, n) -> id */

/* ─── host_gpu ───────────────────────────────────────────────────────── */
STUB_RET_I32(stub_gpu_check, 0)         /* gpu_check() -> 0 (no GPU) */
STUB_RET_I32(stub_gpu_upload, -1)
STUB_VOID(stub_gpu_dispatch)
STUB_RET_I32(stub_gpu_download, -1)
STUB_RET_I32(stub_gpu_shader, -1)

/* ─── host_net ───────────────────────────────────────────────────────── */
STUB_RET_I32(stub_net_open, -1)         /* no networking */
STUB_VOID(stub_net_close)
STUB_RET_I32(stub_net_send, -1)
STUB_RET_I32(stub_net_recv, 0)
STUB_RET_I32(stub_net_status, 0)

/* ─── host_serial ────────────────────────────────────────────────────── */
STUB_RET_I32(stub_ser_open, -1)
STUB_VOID(stub_ser_close)
STUB_RET_I32(stub_ser_tx, 0)
STUB_RET_I32(stub_ser_rx, 0)
STUB_RET_I32(stub_ser_avail, 0)

/* ─── host_sound ─────────────────────────────────────────────────────── */
STUB_VOID(stub_snd_note)                /* note(freq, dur, vol, ch) */
STUB_VOID(stub_snd_off)
STUB_VOID(stub_snd_master)

/* ─── host_win (multi-window WM beyond shell_wm) ────────────────────── */
STUB_RET_I32(stub_win_open, -1)
STUB_VOID(stub_win_close)
STUB_VOID(stub_win_focus)
STUB_VOID(stub_win_title)
STUB_VOID(stub_win_resize)
STUB_VOID(stub_win_move)
STUB_RET_I32(stub_win_count, 0)

/* ─── host_worker ────────────────────────────────────────────────────── */
STUB_RET_I32(stub_worker_start, -1)
STUB_VOID(stub_worker_kill)
STUB_RET_I32(stub_worker_status, 0)

/* ─── Registration ───────────────────────────────────────────────────── */

typedef struct {
    const char* fn_name;
    int n_params;
    int returns;
    native_fn fn;
} stub_def;

static int register_stubs(kernel_t* k, const char* mod_name,
                          const stub_def* stubs, int n) {
    int rc = kernel_register_module(k, mod_name, MODULE_DRIVER_INPROC, NULL);
    if (rc != K_OK) return rc;
    wasm_type p[8] = { WT_I32, WT_I32, WT_I32, WT_I32,
                       WT_I32, WT_I32, WT_I32, WT_I32 };
    for (int i = 0; i < n; i++) {
        rc = kernel_register_function(k, mod_name, stubs[i].fn_name,
                                      stubs[i].n_params > 0 ? p : NULL,
                                      stubs[i].n_params,
                                      stubs[i].returns ? WT_I32 : WT_VOID,
                                      stubs[i].fn, 0, NULL);
        if (rc != K_OK) {
            kernel_unregister_module(k, mod_name);
            return rc;
        }
    }
    return kernel_mark_ready(k, mod_name);
}

int host_stubs_register(kernel_t* k) {
    if (!k) return K_ERR_BAD_ARGS;
    int rc;

    static const stub_def fetch[] = {
        { "host_fetch_get",    2, 1, stub_fetch_get    },
        { "host_fetch_post",   3, 1, stub_fetch_post   },
        { "host_fetch_done",   0, 1, stub_fetch_done   },
        { "host_fetch_status", 0, 1, stub_fetch_status },
        { "host_fetch_len",    0, 1, stub_fetch_len    },
    };
    rc = register_stubs(k, "host_fetch", fetch, sizeof(fetch)/sizeof(*fetch));
    if (rc != K_OK) return rc;

    static const stub_def gfx[] = {
        { "host_gfx_flush",      2, 0, stub_gfx_flush      },
        { "host_gfx_load_sheet", 2, 1, stub_gfx_load_sheet },
    };
    rc = register_stubs(k, "host_gfx", gfx, sizeof(gfx)/sizeof(*gfx));
    if (rc != K_OK) return rc;

    static const stub_def gpu[] = {
        { "host_gpu_check",    0, 1, stub_gpu_check    },
        { "host_gpu_upload",   2, 1, stub_gpu_upload   },
        { "host_gpu_dispatch", 2, 0, stub_gpu_dispatch },
        { "host_gpu_download", 2, 1, stub_gpu_download },
        { "host_gpu_shader",   2, 1, stub_gpu_shader   },
    };
    rc = register_stubs(k, "host_gpu", gpu, sizeof(gpu)/sizeof(*gpu));
    if (rc != K_OK) return rc;

    static const stub_def net[] = {
        { "host_net_open",   1, 1, stub_net_open   },
        { "host_net_close",  0, 0, stub_net_close  },
        { "host_net_send",   2, 1, stub_net_send   },
        { "host_net_recv",   2, 1, stub_net_recv   },
        { "host_net_status", 0, 1, stub_net_status },
    };
    rc = register_stubs(k, "host_net", net, sizeof(net)/sizeof(*net));
    if (rc != K_OK) return rc;

    static const stub_def ser[] = {
        { "host_ser_open",  2, 1, stub_ser_open  },
        { "host_ser_close", 1, 0, stub_ser_close },
        { "host_ser_tx",    3, 1, stub_ser_tx    },
        { "host_ser_rx",    3, 1, stub_ser_rx    },
        { "host_ser_avail", 1, 1, stub_ser_avail },
    };
    rc = register_stubs(k, "host_serial", ser, sizeof(ser)/sizeof(*ser));
    if (rc != K_OK) return rc;

    static const stub_def snd[] = {
        { "host_snd_note",   4, 0, stub_snd_note   },
        { "host_snd_off",    1, 0, stub_snd_off    },
        { "host_snd_master", 1, 0, stub_snd_master },
    };
    rc = register_stubs(k, "host_sound", snd, sizeof(snd)/sizeof(*snd));
    if (rc != K_OK) return rc;

    static const stub_def win[] = {
        { "host_win_open",   5, 1, stub_win_open   },
        { "host_win_close",  1, 0, stub_win_close  },
        { "host_win_focus",  1, 0, stub_win_focus  },
        { "host_win_title",  2, 0, stub_win_title  },
        { "host_win_resize", 3, 0, stub_win_resize },
        { "host_win_move",   3, 0, stub_win_move   },
        { "host_win_count",  0, 1, stub_win_count  },
    };
    rc = register_stubs(k, "host_win", win, sizeof(win)/sizeof(*win));
    if (rc != K_OK) return rc;

    static const stub_def worker[] = {
        { "host_worker_start",  2, 1, stub_worker_start  },
        { "host_worker_kill",   1, 0, stub_worker_kill   },
        { "host_worker_status", 1, 1, stub_worker_status },
    };
    rc = register_stubs(k, "host_worker", worker,
                        sizeof(worker)/sizeof(*worker));

    return rc;
}
