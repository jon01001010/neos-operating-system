// pi_mailbox.c — Pi 3B/3B+ VideoCore property mailbox.
//
// Status registers fixed: MBOX1.STATUS (0x38) for write-side waits,
// MBOX0.STATUS (0x18) for read-side waits.
//
// Address: 0xC0000000 L2-bypass alias for the property channel buffer
// (matches the bare-metal Pi tutorials and NEos's original code).
//
// No dc civac. No drain. Just the basic protocol with bounded spins.

#include "pi_mailbox.h"
#include <stddef.h>

#define MMIO_BASE       0x3F000000UL
#define MBOX_BASE       (MMIO_BASE + 0xB880)

/* The mailbox peripheral has ONE status register at +0x18, shared
 * between the read (0x00) and write (0x20) sides. FULL bit reflects
 * the write side, EMPTY bit reflects the read side. Multiple
 * known-working bare-metal Pi tutorials confirm this layout
 * (bztsrc/raspi3-tutorial, rpi4os, osdev wiki, nctuos).
 *
 * Earlier in this session we tried using a separate 0x38 register
 * for write-side FULL — that turned out to be wrong; 0x38 is
 * undocumented/unused for our case. */
#define MBOX_READ       (*(volatile uint32_t*)(MBOX_BASE + 0x00))
#define MBOX_STATUS     (*(volatile uint32_t*)(MBOX_BASE + 0x18))
#define MBOX_WRITE      (*(volatile uint32_t*)(MBOX_BASE + 0x20))

#define MBOX_FULL       (1u << 31)
#define MBOX_EMPTY      (1u << 30)

#define CH_PROPERTY     8

static inline void dmb(void) { __asm__ volatile ("dmb sy" ::: "memory"); }

int mbox_call(volatile uint32_t* buf) {
    /* Try the 0x40000000 L2-cached bus alias for the buffer address.
     * We've now tried bare physical and 0xC0000000 (L2-bypass), both
     * gave -2. 0x40000000 is the third option — same RAM, viewed by
     * the GPU through its L2 cache. Some firmware versions may
     * specifically expect this for property-channel buffers. */
    uint32_t phys = (uint32_t)(uintptr_t)buf;
    uint32_t bus  = (phys & 0x3FFFFFFFu) | 0x40000000u;
    uint32_t msg  = (bus & ~0xFu) | (CH_PROPERTY & 0xF);

    /* Error codes (negative) tell the caller which spin gave up:
     *   -1 = MBOX1.STATUS stayed FULL forever (CPU can't write to GPU)
     *   -2 = MBOX0.STATUS stayed EMPTY forever (no reply at all)
     *   -3 = got 100 replies but none on our channel
     *   -4 = got a reply on our channel but buf[1] != 0x80000000 */
    uint32_t spin;

    /* Even with caches "off" (SCTLR_EL1.C=0), Cortex-A53 may have stale
     * cache lines from boot ROM / firmware era. The kernel image was
     * loaded by firmware into RAM that might be cached on the CPU side.
     * If the GPU reads our buffer's address from RAM and our values are
     * still sitting in the CPU's L1 D-cache, the GPU sees stale data
     * (likely zeros) and silently discards the request. Multiple bare-
     * metal Pi forum threads confirm this: "make the buffer non-
     * cacheable" or "clean the cache before mailbox writes" both fix
     * the no-reply case.
     *
     * Cortex-A53 L1-D has 64-byte lines. dc civac = clean+invalidate by
     * VA to point of coherency. Walk the buffer (caller passed `buf`
     * but length is in buf[0]). */
    {
        uint32_t buflen = buf[0];
        if (buflen < 64) buflen = 64;
        if (buflen > 1024) buflen = 1024;
        const uint64_t line = 64;
        uint64_t addr = (uint64_t)(uintptr_t)buf & ~(line - 1);
        uint64_t end  = ((uint64_t)(uintptr_t)buf + buflen + line - 1) & ~(line - 1);
        while (addr < end) {
            __asm__ volatile ("dc civac, %0" :: "r"(addr) : "memory");
            addr += line;
        }
        __asm__ volatile ("dsb sy" ::: "memory");
    }

    for (spin = 0; spin < 10000000u; spin++) {
        if (!(MBOX_STATUS & MBOX_FULL)) break;
    }
    if (spin == 10000000u) return -1;

    dmb();
    MBOX_WRITE = msg;

    for (uint32_t outer = 0; outer < 100u; outer++) {
        for (spin = 0; spin < 10000000u; spin++) {
            if (!(MBOX_STATUS & MBOX_EMPTY)) break;
        }
        if (spin == 10000000u) return -2;
        dmb();
        uint32_t r = MBOX_READ;
        if ((r & 0xF) == CH_PROPERTY) {
            return (buf[1] == 0x80000000u) ? 0 : -4;
        }
    }
    return -3;
}

uint32_t mbox_firmware_rev(void) {
    static volatile uint32_t __attribute__((aligned(16))) m[8] = {
        7 * 4, 0, 0x00000001, 4, 0, 0, 0, 0
    };
    if (mbox_call(m) != 0) return 0;
    return m[5];
}

/* Run the ARM cores at their full clock. Unless asked, the firmware may
 * leave them at the lowest rate, which on a Pi 3 is half the full one.
 * Returns the rate now set, in Hz (0 if the firmware did not answer). */
uint32_t mbox_arm_full_speed(void) {
    static volatile uint32_t __attribute__((aligned(16))) m[9];
    /* get max clock rate (0x00030004) of clock 3, the ARM */
    m[0] = 8 * 4; m[1] = 0;
    m[2] = 0x00030004; m[3] = 8; m[4] = 0; m[5] = 3; m[6] = 0;
    m[7] = 0;
    if (mbox_call(m) != 0 || m[6] == 0) return 0;
    uint32_t max = m[6];
    /* set clock rate (0x00038002): clock 3, rate, do not skip turbo */
    m[0] = 9 * 4; m[1] = 0;
    m[2] = 0x00038002; m[3] = 12; m[4] = 0; m[5] = 3; m[6] = max; m[7] = 0;
    m[8] = 0;
    if (mbox_call(m) != 0) return 0;
    return m[6];
}
