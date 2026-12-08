/* arch.c — idle sleep and fault reporting for the Pi 3B/3B+.
 *
 * Idle: the EL1 physical timer is programmed as a wake-up source and the
 * core executes WFI. Interrupts are masked, so the timer interrupt is
 * never taken; it only ends the WFI. arch_idle_init checks that the
 * interrupt really becomes pending before WFI is trusted — if it does
 * not, arch_sleep_ms falls back to a timed wait so the system can never
 * sleep forever.
 */
#include "arch.h"
#include <stdint.h>
#include <stdio.h>

/* BCM2836 per-core interrupt block (same on BCM2837). */
#define CORE0_TIMER_IRQCNTL (*(volatile uint32_t*)0x40000040)
#define CORE0_IRQ_SOURCE    (*(volatile uint32_t*)0x40000060)
#define CNTPNSIRQ           (1u << 1)

static inline uint64_t rd_cntfrq(void) { uint64_t v; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v)); return v; }
static inline uint64_t rd_cntpct(void) { uint64_t v; __asm__ volatile("mrs %0, cntpct_el0" : "=r"(v)); return v; }
static inline void wr_tval(uint64_t v) { __asm__ volatile("msr cntp_tval_el0, %0" : : "r"(v)); }
static inline void wr_ctl(uint64_t v)  { __asm__ volatile("msr cntp_ctl_el0, %0\n isb" : : "r"(v)); }

static int      g_wfi_ok;
static uint64_t g_freq;

static void spin_ticks(uint64_t ticks) {
    uint64_t end = rd_cntpct() + ticks;
    while (rd_cntpct() < end) { __asm__ volatile("yield"); }
}

void arch_idle_init(void) {
    g_freq = rd_cntfrq();
    if (g_freq == 0) return;

    CORE0_TIMER_IRQCNTL |= CNTPNSIRQ;

    /* Self-test: a 1 ms timer must show up as pending within 20 ms. */
    wr_tval(g_freq / 1000);
    wr_ctl(1);
    uint64_t end = rd_cntpct() + g_freq / 50;
    while (rd_cntpct() < end) {
        if (CORE0_IRQ_SOURCE & CNTPNSIRQ) { g_wfi_ok = 1; break; }
    }
    wr_ctl(0);
}

int arch_idle_is_wfi(void) { return g_wfi_ok; }

void arch_sleep_ms(int ms) {
    if (ms <= 0 || g_freq == 0) return;
    uint64_t ticks = g_freq / 1000 * (uint64_t)ms;
    if (!g_wfi_ok) { spin_ticks(ticks); return; }
    wr_tval(ticks);
    wr_ctl(1);                       /* enabled, not masked at the timer */
    __asm__ volatile("wfi");
    wr_ctl(0);
}

/* ── Secondary cores ──────────────────────────────────────────────────
 * The firmware's armstub (arm_64bit=1) parks cores 1-3 in a loop that
 * waits for an address in the spin table at 0xD8 + 8 * core (0xE0, 0xE8,
 * 0xF0) and jumps there; QEMU's raspi3b boot stub does the same. Write
 * the entry, write it out of the cache (the waiting core reads memory
 * with its caches off), and wake it with SEV. A core that entered at
 * _start instead waits for smp_hold (boot.S). A core counts when it
 * checks in, with its MMU on, within CHECKIN_MS; one that is late is
 * never let go and stays parked. */
#define CHECKIN_MS 100
/* A mask of cores 1-3 not to release. The default, 0xE, runs NEos on
 * core 0 alone: on four cores the Pi froze at random (see CLAUDE.md).
 * `make EXTRA_CFLAGS=-DNEOS_SKIP_CORES=0` builds the four-core kernel. */
#ifndef NEOS_SKIP_CORES
#define NEOS_SKIP_CORES 0xE
#endif

extern void secondary_start(void);
extern volatile uint64_t smp_hold;
extern void arch_mmu_publish(void);
extern void kernel_secondary_main(int core);
static volatile int g_alive[4], g_go[4];

/* Periodic wake-up events (CNTKCTL_EL1.EVNTEN), so a WFE never sleeps
 * for long even if an SEV is missed: one every 2^12 counter ticks
 * (about 0.2 ms at 19.2 MHz). */
static void event_stream_on(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, cntkctl_el1" : "=r"(v));
    v &= ~0xF4ull;
    v |= (11ull << 4) | (1ull << 2);
    __asm__ volatile("msr cntkctl_el1, %0\n isb" : : "r"(v));
}

int arch_smp_start(int* cores, int max) {
    int n = 0;
    cores[n++] = 0;
    if (!arch_mmu_is_on() || max < 2) return n;
    if (g_freq == 0) g_freq = rd_cntfrq();
    arch_mmu_publish();
    event_stream_on();
    smp_hold = 1;
    arch_cache_flush((const void*)&smp_hold, sizeof smp_hold);
    for (int c = 1; c < 4 && n < max; c++) {
        if (NEOS_SKIP_CORES & (1 << c)) continue;
        volatile uint64_t* spin = (volatile uint64_t*)(uintptr_t)(0xD8 + 8 * c);
        *spin = (uint64_t)(uintptr_t)secondary_start;
        arch_cache_flush((const void*)spin, 8);
        __asm__ volatile("dsb sy\n sev");
        uint64_t end = rd_cntpct() + (g_freq ? g_freq / 1000 * CHECKIN_MS : 10000000);
        while (!__atomic_load_n(&g_alive[c], __ATOMIC_ACQUIRE) && rd_cntpct() < end)
            __asm__ volatile("yield");
        if (!__atomic_load_n(&g_alive[c], __ATOMIC_ACQUIRE)) continue;
        cores[n++] = c;
    }
    return n;
}

/* Let a counted core go on into the kernel. */
void arch_smp_go(int core) {
    __atomic_store_n(&g_go[core], 1, __ATOMIC_RELEASE);
    __asm__ volatile("dsb ish\n sev");
}

/* boot.S calls this on each secondary core with its MMU and caches on. */
void arch_secondary_main(int core) {
    event_stream_on();
    __atomic_store_n(&g_alive[core], 1, __ATOMIC_RELEASE);
    __asm__ volatile("dsb ish\n sev");
    while (!__atomic_load_n(&g_go[core], __ATOMIC_ACQUIRE))
        __asm__ volatile("wfe");
    kernel_secondary_main(core);
    for (;;) __asm__ volatile("wfe");
}

/* Called from the vector table on any exception. Never returns. */
void arch_exception(void) {
    static int nested;
    uint64_t el, esr, elr, far;
    __asm__ volatile("mrs %0, CurrentEL" : "=r"(el));
    el = (el >> 2) & 3;
    if (el == 2) {
        __asm__ volatile("mrs %0, esr_el2" : "=r"(esr));
        __asm__ volatile("mrs %0, elr_el2" : "=r"(elr));
        __asm__ volatile("mrs %0, far_el2" : "=r"(far));
    } else {
        __asm__ volatile("mrs %0, esr_el1" : "=r"(esr));
        __asm__ volatile("mrs %0, elr_el1" : "=r"(elr));
        __asm__ volatile("mrs %0, far_el1" : "=r"(far));
    }
    if (!nested) {
        nested = 1;
        printf("\n*** NEos fault (EL%d, core %d) ***\n", (int)el, arch_core_id());
        printf("  class 0x%02x  syndrome 0x%08x\n",
               (unsigned)((esr >> 26) & 0x3f), (unsigned)esr);
        printf("  at  0x%016llx\n", (unsigned long long)elr);
        printf("  addr 0x%016llx\n", (unsigned long long)far);
        printf("System halted.\n");
    }
    for (;;) { __asm__ volatile("wfe"); }
}

/* ── Power ────────────────────────────────────────────────────────────
 * Restart goes through the watchdog: a short timeout and a full reset.
 * Halt masks interrupts and sleeps for good. Neither returns. */
#define PM_RSTC   (*(volatile uint32_t*)0x3F10001C)
#define PM_WDOG   (*(volatile uint32_t*)0x3F100024)
#define PM_PASSWD 0x5A000000u

void arch_restart(void) {
    PM_WDOG = PM_PASSWD | 10;
    PM_RSTC = PM_PASSWD | 0x20;
    for (;;) { __asm__ volatile("yield"); }
}

/* The hardware watchdog: once armed, the Pi restarts unless it is fed
 * within `seconds` (1..15). The boot loop feeds it on each pass, where it
 * wakes anyway, so nothing more runs; it fires only when core 0 is stuck.
 * 0 disarms it. */
static int g_wdog_ticks;

void arch_watchdog(int seconds) {
    if (seconds <= 0) {
        g_wdog_ticks = 0;
        PM_RSTC = PM_PASSWD | 0x102;
        return;
    }
    if (seconds > 15) seconds = 15;
    g_wdog_ticks = seconds << 16;
    PM_WDOG = PM_PASSWD | (uint32_t)g_wdog_ticks;
    PM_RSTC = PM_PASSWD | (PM_RSTC & ~0x30u) | 0x20;
}

void arch_watchdog_feed(void) {
    if (g_wdog_ticks) PM_WDOG = PM_PASSWD | (uint32_t)g_wdog_ticks;
}

void arch_halt(void) {
    __asm__ volatile("msr daifset, #0xf");
    for (;;) { __asm__ volatile("wfi"); }
}

/* ─── The SoC's random number generator (bcm2835-rng) ─────────────────
 * 0x3F104000: CTRL (+0, bit 0 RBGEN), STATUS (+4: the warm-up count to
 * throw away when written; the words ready in bits 24-31 when read),
 * DATA (+8), INT_MASK (+0x10, bit 0 masks its interrupt). As Linux's
 * bcm2835-rng.c does it. One word, mixed with the tick counter; if the
 * generator gives nothing within ~50 ms, the tick counter alone. */
#define RNG_BASE   0x3F104000UL
#define RNG_CTRL   (*(volatile uint32_t*)(RNG_BASE + 0x00))
#define RNG_STATUS (*(volatile uint32_t*)(RNG_BASE + 0x04))
#define RNG_DATA   (*(volatile uint32_t*)(RNG_BASE + 0x08))
#define RNG_MASK   (*(volatile uint32_t*)(RNG_BASE + 0x10))
uint32_t arch_random32(void) {
    static int on;
    if (!on) {
        RNG_MASK |= 1;
        RNG_STATUS = 0x40000;
        RNG_CTRL |= 1;
        on = 1;
    }
    uint64_t end = rd_cntpct() + (g_freq ? g_freq / 20 : 1000000);
    uint32_t v = (uint32_t)rd_cntpct();
    while (rd_cntpct() < end) {
        if (RNG_STATUS >> 24) { v ^= RNG_DATA; break; }
    }
    return v ^ (uint32_t)(rd_cntpct() >> 3);
}
