/* host_genesis.h — load NB modules from the genesis pool by name.
 *
 * The genesis pool is the 134-module table embedded in the kernel
 * image (see genesis_table.h). At boot time the kernel loads a
 * fixed subset of these. This primitive lets a running module load
 * additional ones on demand — typically driven by the terminal's
 * `load <name>` command.
 *
 * Functions:
 *   host_load_genesis(name_addr) -> i32
 *       Read a NUL-terminated module short-name from caller memory
 *       (e.g. "cortex"), look up "g_<name>" in the genesis table,
 *       and call shell_load_nb_source. Returns 0 on success, or a
 *       negative error code:
 *         -1  module name not in genesis pool
 *         -2  caller memory unreadable
 *         -3  shell_load_nb_source returned non-zero (but the
 *             attempt wasn't itself an error — module may already
 *             be loaded, etc.)
 */
#ifndef HOST_GENESIS_H
#define HOST_GENESIS_H

#include "kernel.h"
#include "shell_host.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int (*host_genesis_mem_read)(void* user, uint32_t addr,
                                      uint8_t* buf, size_t max_len,
                                      size_t* out_len);

typedef struct {
    shell_t*               sh;
    host_genesis_mem_read  mem_read;
    void*                  mem_user;
} host_genesis_config;

int host_genesis_register(kernel_t* k, const char* module_name,
                          const host_genesis_config* cfg);

void host_genesis_shutdown(kernel_t* k, const char* module_name);

#ifdef __cplusplus
}
#endif
#endif
