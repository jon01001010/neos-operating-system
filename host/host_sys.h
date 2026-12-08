/* host_sys.h — system events for NB modules.
 *
 * Registered under the module name "host_sys":
 *
 *   host_key_poll() -> i32
 *       Next key from the console, or -1 if none is waiting. Printable
 *       keys and control codes are returned as their byte value. Escape
 *       sequences are decoded:
 *           1 = up, 2 = down, 3 = right, 4 = left   (ESC [ A/B/C/D)
 *           27 = Escape pressed on its own
 *           256 Home, 257 End, 258 Page Up, 259 Page Down,
 *           260 Shift-Left, 261 Shift-Right (see host_sys.c)
 *       Other bytes are passed through unchanged (Enter is usually 13,
 *       Backspace 127 or 8, depending on the terminal).
 *
 * The shell adds host_load_source to the same module (see shell_host.c).
 */
#ifndef HOST_SYS_H
#define HOST_SYS_H

#include "kernel.h"

typedef struct {
    int     (*getc)(void);    /* non-blocking byte read; -1 if none */
    int32_t (*now_ms)(void);  /* monotonic milliseconds */
} host_sys_config;

int host_sys_register(kernel_t* k, const char* module_name,
                      const host_sys_config* cfg);

/* 1 if host_key_poll would return a key right now. The platform idle
 * loop uses this to decide whether to wake the session module. */
int host_sys_key_pending(void);

#endif
