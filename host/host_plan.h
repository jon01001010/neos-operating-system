/* host_plan.h — the cortex service: plans, name hashes, weights.
 *
 * A module (the cortex) writes a plan, a list of i32 steps, in its own
 * memory and asks this service to run it. Each call step names a module
 * and a function by the FNV-32 hash of their names; the service finds
 * them in the kernel registry and calls them through the kernel, so a
 * plan can use any function of any module, on any core.
 *
 * Registered under the module name "host_cortex":
 *
 *   host_plan_run(addr, len) -> i32     run a plan; the last result, or -1
 *   host_plan_result() -> i32           the last result of the last plan
 *   host_plan_step(i, what) -> i32      step i of the last plan:
 *                                       what 0 its result, 1 its state,
 *                                       2 the parameter count of its function
 *   host_hash_name(addr) -> i32         FNV-32 of a NUL-terminated name
 *   host_module_count() -> i32          number of registered NB modules
 *   host_weight_set(src, dst, w)        set the weight of the pair (hashes)
 *   host_weight_get(src, dst) -> i32    its weight, 0 if none
 *
 * See host_plan.c for the plan format and docs/MODULES.md for programs.
 */
#ifndef HOST_PLAN_H
#define HOST_PLAN_H

#include "kernel.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /* read the calling module's memory */
    int (*mem_read)(void* user, uint32_t addr, uint8_t* buf,
                    size_t max_len, size_t* out_len);
    /* copy a string into a module's memory (see host_dispatch.h):
     * 0 copied (*out_addr set), 1 target is a host service, -1 error */
    int (*bridge_str)(const char* target_module, const uint8_t* bytes,
                      uint32_t len, uint32_t* out_addr);
    /* read / replace a data block of a module (saved with its file) */
    int (*data_get)(const char* module, const char* block, char* out, int max);
    int (*data_put)(const char* module, const char* block, const char* text, int len);
    /* the name of the module that is running (the caller of a host
     * service): 0, or -1 if none */
    int (*caller)(char* out, size_t max);
} host_plan_config;

int host_plan_register(kernel_t* k, const char* module_name,
                       const host_plan_config* cfg);

/* FNV-32 of a C string, as host_hash_name computes it. */
uint32_t host_plan_hash(const char* s);

#ifdef __cplusplus
}
#endif
#endif
