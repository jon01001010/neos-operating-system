/* host_clipboard.h — native host-function module for clipboard I/O.
 *
 * Four functions matching the live host's extern table:
 *
 *   host_clip_write(addr, len)      — copy `len` bytes from app memory
 *                                     at `addr` to the system clipboard
 *   host_clip_read(addr, max) -> i32 — read clipboard into app memory
 *                                      at `addr`, return bytes written
 *   host_clip_len() -> i32           — current clipboard length
 *   host_clip_clear()                — clear the clipboard
 *
 * The `addr` arguments are offsets into the *calling NB module's*
 * linear memory (typically the clip module's memory). We read/write
 * through callbacks supplied in host_clipboard_config.
 *
 * Backends:
 *
 *   HOST_CLIPBOARD_BACKEND_MEMORY (default)
 *     In-process byte buffer. Fast, test-friendly, doesn't leave the
 *     process.
 *
 *   HOST_CLIPBOARD_BACKEND_FILE
 *     Uses a file at cfg.path as the clipboard's persistent storage.
 *     Allows cross-process sharing in simple deployments.
 *
 *   HOST_CLIPBOARD_BACKEND_XCLIP (compile with -DHOST_CLIPBOARD_USE_XCLIP)
 *     Shells out to `xclip` (must be installed) to read/write the
 *     real system clipboard on Linux X11.
 *
 *   HOST_CLIPBOARD_BACKEND_NULL
 *     Silently discards writes, reads always return 0 bytes.
 */
#ifndef HOST_CLIPBOARD_H
#define HOST_CLIPBOARD_H

#include "kernel.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    HOST_CLIPBOARD_BACKEND_MEMORY = 0,
    HOST_CLIPBOARD_BACKEND_FILE   = 1,
    HOST_CLIPBOARD_BACKEND_XCLIP  = 2,
    HOST_CLIPBOARD_BACKEND_NULL   = 3,
} host_clipboard_backend;

/* Memory-bridge callbacks. Same shape as host_persist. */
typedef int (*host_clipboard_mem_read) (void* user, uint32_t addr,
                                        uint8_t* buf, size_t max_len,
                                        size_t* out_len);
typedef int (*host_clipboard_mem_write)(void* user, uint32_t addr,
                                        const uint8_t* buf, size_t len);

typedef struct {
    host_clipboard_backend backend;

    host_clipboard_mem_read  mem_read;
    host_clipboard_mem_write mem_write;
    void*                    mem_user;

    /* FILE backend: path to clipboard storage file. Required if
     * backend == FILE. */
    const char* path;

    /* Clipboard max bytes. Default: 1 MiB. Writes exceeding this
     * are truncated. */
    uint32_t max_bytes;
} host_clipboard_config;

int  host_clipboard_backend_available(host_clipboard_backend b);
const char* host_clipboard_backend_name(host_clipboard_backend b);

int  host_clipboard_register(kernel_t* k, const char* module_name,
                             const host_clipboard_config* cfg);

int  host_clipboard_reconfigure(const char* module_name,
                                const host_clipboard_config* cfg);

void host_clipboard_shutdown(kernel_t* k, const char* module_name);

/* Direct access for tests: current clipboard size + raw pointer to
 * the contents (memory backend only). Pointer valid until next write. */
int            host_clipboard_size (const char* module_name);
const uint8_t* host_clipboard_data (const char* module_name);

/* The live host's NB `clip` module, shipped as embedded source. */
extern const char host_clipboard_nb_source[];

#ifdef __cplusplus
}
#endif
#endif
