/* host_kreg.h — kernel-registry introspection primitives.
 *
 * Provides four host-call functions that expose the kernel's module/
 * function registry to NB modules. Used by the terminal to implement
 * `modules` and `exports <mod>` commands without any new kernel APIs —
 * everything here is a thin wrapper around kernel_list_modules /
 * kernel_list_functions.
 *
 * Functions registered under the module name (typically "host_kreg"):
 *
 *   host_kmod_count() -> i32
 *       Returns the number of registered modules in the kernel.
 *
 *   host_kmod_name(idx, dst_addr, max_len) -> i32
 *       Copy the name of module #idx into caller memory at dst_addr.
 *       Writes at most max_len bytes; returns bytes written (NOT
 *       including any trailing NUL — caller may NUL-terminate using
 *       max_len > name_len). Returns -1 on out-of-range idx or write
 *       failure.
 *
 *   host_kfn_count(name_addr) -> i32
 *       Read NUL-terminated module name from caller memory at name_addr,
 *       return count of functions registered for that module. Returns
 *       -1 if the module is not found.
 *
 *   host_kfn_name(name_addr, idx, dst_addr, max_len) -> i32
 *       Like host_kmod_name but for the idx-th function of the module
 *       named at name_addr. Returns bytes written, or -1 on error.
 *
 *   host_kfn_params(name_addr, idx) -> i32
 *       The parameter count of the idx-th function of the module, plus
 *       256 if it returns a value. -1 on error.
 *
 * All of these primitives use the per-runtime mem_read/mem_write helpers
 * registered with shell_host (primary_mem_read / primary_mem_write).
 */
#ifndef HOST_KREG_H
#define HOST_KREG_H

#include "kernel.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Same memory-bridge callback shape as host_log uses. */
typedef int (*host_kreg_mem_read)(void* user, uint32_t addr, uint8_t* buf,
                                   size_t max_len, size_t* out_len);
typedef int (*host_kreg_mem_write)(void* user, uint32_t addr,
                                    const uint8_t* buf, size_t len);

typedef struct {
    host_kreg_mem_read   mem_read;
    host_kreg_mem_write  mem_write;
    void*                mem_user;
} host_kreg_config;

/* Register the four primitives under module_name (typically "host_kreg")
 * with the given kernel. Module is registered MODULE_DRIVER_INPROC and
 * marked ready immediately. The config is copied internally. */
int host_kreg_register(kernel_t* k, const char* module_name,
                       const host_kreg_config* cfg);

void host_kreg_shutdown(kernel_t* k, const char* module_name);

#ifdef __cplusplus
}
#endif
#endif
