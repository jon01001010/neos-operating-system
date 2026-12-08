/* host_dispatch.h — calls through the kernel, by the function's name.
 *
 *   i32 host_call(fn_name_ptr, args_ptr, n_args, str_mask)
 *   i32 host_post(fn_name_ptr, args_ptr, n_args)
 *   i32 host_call_ok()
 *   i32 host_providers(fn_name_ptr)
 *
 * name only the function: the kernel finds the one module that provides
 * it (kernel_provider; the lookup is cached until a module comes or
 * goes). A name no module, or more than one, provides fails: -1, and
 * host_call_ok() returns 0. This is how modules call each other, and how
 * a module calls a function whose name is data (what the user typed in
 * the terminal, the repl or the IDE; `<prefix>_tick` from the registry).
 * No call names a module.
 *
 *   fn_name_ptr  address in the caller's memory of the NUL-terminated
 *                function name
 *   args_ptr     address of n_args little-endian i32 values (0..16)
 *   str_mask     bit i set: args[i] is the address of a NUL-terminated
 *                string, copied into the callee's memory
 *
 * host_providers says how many modules provide a function (0, 1, more).
 *
 * The trampoline (shell_wasm_invoker) saves/restores g_primary_rt, so
 * callee memory isolation works exactly as for ordinary cross-module
 * calls.
 */
#ifndef HOST_DISPATCH_H
#define HOST_DISPATCH_H

#include "kernel.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /* Memory-bridge callbacks — same shape as host_persist/host_draw cfg.
     * The dispatch primitive uses these to read the module/function name
     * strings and the i32 args array out of the caller's linear memory. */
    int (*mem_read)(void* user, uint32_t addr,
                    uint8_t* buf, size_t max_len, size_t* out_len);
    void* mem_user;  /* unused; primary_rt is read via extern */

    /* Optional: bridge a string from caller memory into the target
     * module's bridge region. Used by host_call's str_mask. The
     * caller (shell_host) wires this so host_dispatch doesn't need
     * direct access to the app table. Returns 0 on success and writes
     * the destination address (in target module's memory) to *out_addr.
     * Returns non-zero on failure (target not found, bridge full, etc). */
    int (*bridge_str)(const char* target_module,
                      const uint8_t* bytes, uint32_t len,
                      uint32_t* out_addr);

    /* Optional: called after host_post posted (or ran) a call
     * into `module`, with the kernel lock held (the shell draws the
     * module's last finished frame here). */
    void (*after_post)(const char* module);
} host_dispatch_config;

int  host_dispatch_register(kernel_t* k, const char* module_name,
                            const host_dispatch_config* cfg);
void host_dispatch_shutdown(kernel_t* k, const char* module_name);

#ifdef __cplusplus
}
#endif
#endif
