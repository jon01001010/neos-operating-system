/* host_log.h — native host-function module providing logging.
 *
 * Registers as a MODULE_DRIVER_INPROC with the kernel. Exposes:
 *
 *   host_print(i32)        — print integer to the configured sink
 *   host_printnum(i32)     — alias for host_print (the NB ABI uses both)
 *   host_print_str(i32)    — read NUL-terminated string from app memory
 *                            at the given address; print it
 *
 * The string variant takes a pointer into the app's linear memory.
 * Since app memory is per-runtime, the host_log module needs a way to
 * resolve that pointer. We accept a memory-read callback at registration
 * time. When NULL, host_print_str just prints "<addr=N>" as a fallback.
 *
 * The sink is also configurable: stdout (default), a FILE*, a callback,
 * or "/dev/null" (silent — useful for tests). Sinks are global-per-
 * registration; if you want per-app sinks, register multiple instances
 * under different module names.
 *
 * The companion log.nb module from the live host (a ringbuffer in NB
 * code) is shipped as host_log_nb_source so callers can load it with
 * the same nb-parse / nb-emit pipeline as any other module. host_print
 * does NOT depend on it; if the log module isn't loaded, the ringbuffer
 * write is silently skipped.
 */
#ifndef HOST_LOG_H
#define HOST_LOG_H

#include "kernel.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ─── Sink configuration ─────────────────────────────────────────────── */

typedef enum {
    HOST_LOG_STDOUT = 0,  /* default — print to stdout */
    HOST_LOG_STDERR = 1,
    HOST_LOG_FILE   = 2,  /* user-provided FILE* in cfg.file */
    HOST_LOG_CB     = 3,  /* user-provided callback */
    HOST_LOG_NULL   = 4,  /* drop everything (testing) */
} host_log_sink;

/* User callback, called once per print operation. Receives the rendered
 * line (NUL-terminated). User retains ownership; do not free. */
typedef void (*host_log_cb)(void* user, const char* line);

/* Optional bridge for reading from app linear memory. The interp/runtime
 * layer hands the kernel a pointer and a length; host_log uses this to
 * resolve string pointers. If unset, host_print_str degrades to printing
 * the raw address. */
typedef int (*host_log_mem_read)(void* user,
                                 uint32_t addr,
                                 uint8_t* buf,
                                 size_t max_len,
                                 size_t* out_len);
/* Reads up to max_len bytes from app memory at addr into buf, stopping
 * at first NUL. Returns 0 on success; sets *out_len to bytes copied
 * (excluding NUL). Returns non-zero on out-of-bounds or other error. */

typedef struct {
    host_log_sink     sink;
    void*             file;       /* FILE* if sink == HOST_LOG_FILE */
    host_log_cb       cb;
    void*             cb_user;
    host_log_mem_read mem_read;
    void*             mem_user;
    /* Optional: send writes to a ring buffer module (e.g., the log NB
     * module). If non-NULL and registered with the kernel, host_print
     * will also call <ringbuf_module>.log_write(level, value, ts). */
    const char*       ringbuf_module;
    kernel_t*         kernel;     /* needed if ringbuf_module is set */
} host_log_config;

/* ─── Registration ───────────────────────────────────────────────────── */

/* Register the host-log functions with a kernel under the given module
 * name (typically "host_log"). The module is registered as
 * MODULE_DRIVER_INPROC and marked READY immediately.
 *
 * The config is copied internally; caller may free or reuse it after
 * registration returns. */
int host_log_register(kernel_t* k, const char* module_name,
                      const host_log_config* cfg);

/* Update the sink configuration after registration. Useful for swapping
 * stdout for a callback at runtime (e.g., to pipe app output to a UI
 * panel). */
int host_log_reconfigure(const char* module_name,
                         const host_log_config* cfg);

/* Tear down — unregisters from the kernel and frees state. */
void host_log_shutdown(kernel_t* k, const char* module_name);

/* ─── Embedded NB ringbuffer module ──────────────────────────────────── */

/* The text of the `log` NB module from the live host. Compile and load
 * with nb-parse + nb-emit-bytecode + runtime if you want the in-memory
 * ringbuffer. Defines: log_write, log_read, log_count, log_level,
 * log_clear, log_reset, log_init. */
extern const char host_log_nb_source[];

#ifdef __cplusplus
}
#endif
#endif
