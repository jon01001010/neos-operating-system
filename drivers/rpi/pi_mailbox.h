// pi_mailbox.h — VideoCore property-mailbox interface for Pi 3B.
//
// The mailbox is the way the ARM CPU talks to the VideoCore GPU on
// Broadcom BCM283x SoCs. Used here for: framebuffer allocation,
// firmware-version queries, and (later) USB power control.
#ifndef PI_MAILBOX_H
#define PI_MAILBOX_H

#include <stdint.h>

/* Submit a property-tag buffer to channel 8 (property channel) and
 * spin until the GPU writes the response. Buffer must be 16-byte
 * aligned and have its first u32 set to total size in bytes. Returns
 * 0 on success, non-zero on transport error. */
int  mbox_call(volatile uint32_t* buf);

/* Convenience: get firmware revision (sanity-check that mailbox is alive). */
uint32_t mbox_firmware_rev(void);

/* Run the ARM cores at their full clock; returns the rate in Hz, 0 if unknown. */
uint32_t mbox_arm_full_speed(void);

#endif
