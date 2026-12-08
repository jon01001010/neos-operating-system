/* pi_timer.c — system timer wrapper for Pi 3B.
 *
 * Two timer sources combined:
 *  - BCM2837 system timer (MMIO 0x3F003000): free-running 64-bit
 *    counter at 1 MHz, so 1 tick = 1 microsecond. Real hardware
 *    only — QEMU's raspi3b doesn't emulate it (always reads 0).
 *  - ARM generic timer (CNTPCT_EL0): always available, including
 *    QEMU. Frequency from CNTFRQ_EL0 (typically 19.2 MHz on Pi 3,
 *    62.5 MHz on Pi 4).
 *
 * pi_timer_us() prefers the system timer if it's running and
 * falls back to CNTPCT translated to microseconds. This means
 * code can use one API and get sane microseconds on both
 * QEMU and real Pi.
 *
 * Uses bzt's MIT-licensed delays.c (third_party/bzt-raspi3/)
 * for the system-timer read; we expose it through pi_timer.h
 * with NEos's naming and fallback logic.
 */

#include "pi_timer.h"
#include <stdint.h>

/* From bzt's delays.c — declared here since delays.h doesn't
 * include unistd.h-style sized types. */
extern unsigned long get_system_timer(void);

static inline uint64_t cntpct(void) {
    uint64_t v;
    __asm__ volatile ("mrs %0, cntpct_el0" : "=r"(v));
    return v;
}

static inline uint64_t cntfrq(void) {
    uint64_t v;
    __asm__ volatile ("mrs %0, cntfrq_el0" : "=r"(v));
    return v;
}

uint64_t pi_timer_us(void) {
    /* Try system timer first (real hardware path). */
    uint64_t st = (uint64_t)get_system_timer();
    if (st != 0) return st;   /* sysT is alive — 1MHz = 1us per tick */

    /* QEMU fallback: convert CNTPCT to microseconds. */
    uint64_t freq = cntfrq();
    if (freq == 0) freq = 19200000;   /* sane default for Pi 3 */
    return (cntpct() * 1000000ULL) / freq;
}

void pi_timer_wait_us(uint32_t us) {
    uint64_t start = pi_timer_us();
    while ((pi_timer_us() - start) < (uint64_t)us) {
        /* spin */
    }
}

void pi_timer_wait_ms(uint32_t ms) {
    pi_timer_wait_us(ms * 1000u);
}

int pi_timer_source(void) {
    /* 1 = system timer (real Pi), 0 = generic timer (QEMU/fallback) */
    return (get_system_timer() != 0) ? 1 : 0;
}
