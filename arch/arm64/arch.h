/* arch.h — AArch64 / BCM2837 platform services used by the boot code. */
#ifndef NEOS_ARCH_H
#define NEOS_ARCH_H

/* Prepare low-power sleep. Call once at boot. */
void arch_idle_init(void);

/* Sleep the CPU for about `ms` milliseconds (WFI when a timer wake-up
 * is available, otherwise a timed wait). */
void arch_sleep_ms(int ms);

/* 1 if arch_sleep_ms really halts the CPU, 0 if it has to spin. */
int arch_idle_is_wfi(void);

/* Turn on the MMU and the caches (identity map). Call first at boot. */
void arch_mmu_init(void);
int  arch_mmu_is_on(void);

/* Write a range out of the data cache and forget it, so memory shared
 * with the firmware is seen the same from both sides. */
void arch_cache_flush(const void* addr, unsigned long size);

/* Make a range uncached (used for the framebuffer). */
void arch_mmu_uncache(const void* addr, unsigned long size);

/* Reset the board through the watchdog / stop the CPU. Neither returns. */
void arch_restart(void);
void arch_halt(void);

/* The hardware watchdog: armed for `seconds` (1..15, 0 off); fed by the
 * boot loop. */
void arch_watchdog(int seconds);
void arch_watchdog_feed(void);

/* Which core this is (0-3). */
static inline int arch_core_id(void) {
    unsigned long v;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(v));
    return (int)(v & 3);
}

/* Release the secondary cores and count those that check in. Fills
 * cores[] with the ids of the running cores (core 0 first) and returns
 * how many there are. The counted cores wait until arch_smp_go. */
int  arch_smp_start(int* cores, int max);
void arch_smp_go(int core);

/* Set up the serial port (PL011 on GPIO 14/15, 115200 8N1). */
void uart_init(void);

#endif
