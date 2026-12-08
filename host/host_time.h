/* host_time.h — host_time_ms primitive.
 *
 * Any NB module that wants to know the current time asks the kernel via
 * `host_time_ms()`. The kernel reads the ARM Generic Timer (CNTVCT_EL0)
 * and converts to milliseconds-since-boot using CNTFRQ_EL0.
 *
 * Modules never read hardware directly. Modules don't track time
 * themselves (the clock module used to count frames; that's gone now).
 * The kernel owns the time source.
 *
 * API to NB:
 *   i32 host_time_ms()   — milliseconds since boot, wraps at ~24.8 days
 */
#ifndef HOST_TIME_H
#define HOST_TIME_H

#include "kernel.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Register the host_time module with the kernel under `module_name`.
 * Returns K_OK on success. */
int host_time_register(kernel_t* k, const char* module_name);

/* Tear down. */
void host_time_shutdown(kernel_t* k, const char* module_name);

/* Public C helper — same value as the host_time_ms NB extern returns,
 * usable from anywhere in the kernel (e.g. host_persist's activity
 * ring uses it to timestamp save/load/delete events). */
int32_t host_time_now_ms(void);

#ifdef __cplusplus
}
#endif
#endif
