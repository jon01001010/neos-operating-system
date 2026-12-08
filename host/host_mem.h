/* host_mem.h — host_mem_request and friends.
 *
 * Genesis modules (translate, ml, network, gpu) call host_mem_request(size)
 * to bump-allocate space inside their own linear memory. They treat the
 * return value as a memory address (offset within their own memory) and
 * use load/store on it.
 *
 * Implementation: we maintain a per-runtime high-water mark. Each call to
 * host_mem_request bumps the HWM by `size` (page-rounded) and returns the
 * old HWM. If the bump would exceed the runtime's memory_size, we return
 * -1 (matching the JS host's failure mode). Modules that gracefully handle
 * -1 will work; ones that don't will trap on the first OOB load/store.
 */
#ifndef HOST_MEM_H
#define HOST_MEM_H

#include "kernel.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Register the host_mem module with the kernel under `module_name`.
 * Returns K_OK on success. */
int host_mem_register(kernel_t* k, const char* module_name);

/* Tear down. */
void host_mem_shutdown(kernel_t* k, const char* module_name);

#ifdef __cplusplus
}
#endif
#endif
