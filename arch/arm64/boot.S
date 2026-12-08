// boot.S — Raspberry Pi 3B/3B+ bare-metal AArch64 entry
//
// Core 0 enters at _start, normally in EL2, drops to EL1, masks
// interrupts, installs an exception vector table (so a fault prints a
// report instead of hanging silently), sets up the stack and FP, clears
// BSS and calls kernel_main.
//
// Cores 1-3: with arm_64bit=1 the firmware's armstub (and QEMU's boot
// stub) keeps them spinning on the spin-table words at 0xE0, 0xE8, 0xF0;
// arch_smp_start (arch.c) writes `secondary_start` there and wakes them.
// A secondary core that enters at _start instead (firmware without a
// spin table) waits here until core 0 sets smp_hold, then takes the same
// path. Each secondary drops to EL1 the same way, gets its own stack and
// exception stack, enables FP, turns on the MMU and caches with the
// values core 0 published (arch_mmu_init) and calls arch_secondary_main.

.macro  DROP_TO_EL1 done
    mrs     x0, CurrentEL
    lsr     x0, x0, #2
    and     x0, x0, #3
    cmp     x0, #2
    b.ne    \done
    // The firmware starts us in EL2. Drop to EL1, where the MMU and
    // caches are set up: EL1 is AArch64, the timers are open to EL1, and
    // interrupts stay masked across the return.
    mov     x0, #(1 << 31)
    msr     hcr_el2, x0
    mov     x0, #0x0800
    movk    x0, #0x30d0, lsl #16
    msr     sctlr_el1, x0
    mrs     x0, cnthctl_el2
    orr     x0, x0, #3
    msr     cnthctl_el2, x0
    msr     cntvoff_el2, xzr
    mov     x0, #0x3c5              // EL1h, DAIF masked
    msr     spsr_el2, x0
    adr     x0, \done
    msr     elr_el2, x0
    eret
.endm

.section ".text.boot"
.global _start
_start:
    mrs     x0, mpidr_el1
    and     x0, x0, #3
    cbz     x0, 2f
    // A secondary core that came here directly: wait to be released.
    msr     daifset, #0xf
1:  wfe
    ldr     x1, =smp_hold
    ldr     x1, [x1]
    cbz     x1, 1b
    b       secondary_start

2:  // Interrupts stay masked for the whole run. They are used only as
    // wake-up events for WFI (see arch.c), never taken as exceptions.
    msr     daifset, #0xf
    DROP_TO_EL1 3f
3:  ldr     x1, =vectors
    msr     vbar_el1, x1
    isb

    ldr     x0, =__stack_top
    mov     sp, x0

    // Enable FP/SIMD in EL1 (CPACR_EL1.FPEN = 0b11)
    mrs     x0, cpacr_el1
    orr     x0, x0, #(3 << 20)
    msr     cpacr_el1, x0
    isb

    // zero BSS
    ldr     x0, =__bss_start
    ldr     x1, =__bss_end
5:  cmp     x0, x1
    b.ge    6f
    str     xzr, [x0], #8
    b       5b

6:  bl      kernel_main
7:  wfe
    b       7b

// ── Secondary cores ─────────────────────────────────────────────────
// Entered from the spin table (or from _start above) with the MMU off.
// Nothing here writes to memory before the MMU and caches are on.
.global secondary_start
secondary_start:
    msr     daifset, #0xf
    DROP_TO_EL1 10f
10: mrs     x19, mpidr_el1
    and     x19, x19, #3
    ldr     x1, =vectors
    msr     vbar_el1, x1

    // Stack: core n uses the n-th secondary stack (see link.ld).
    ldr     x0, =__stack2_top
    ldr     x1, =__stack2_size
    sub     x2, x19, #1
    msub    x0, x1, x2, x0
    mov     sp, x0

    mrs     x0, cpacr_el1
    orr     x0, x0, #(3 << 20)
    msr     cpacr_el1, x0
    isb

    // Forget this core's own L1 data cache (level 1 only: the L2 is
    // shared with core 0 and holds its data).
    msr     csselr_el1, xzr
    isb
    mrs     x0, ccsidr_el1
    and     x1, x0, #7
    add     x1, x1, #4              // log2(line size)
    ubfx    x2, x0, #3, #10         // ways - 1
    ubfx    x3, x0, #13, #15        // sets - 1
    clz     w4, w2                  // way shift
11: mov     x5, x3
12: lsl     x6, x2, x4
    lsl     x7, x5, x1
    orr     x6, x6, x7
    dc      isw, x6
    subs    x5, x5, #1
    b.ge    12b
    subs    x2, x2, #1
    b.ge    11b
    dsb     sy

    // MMU and caches with the tables and values core 0 built.
    ldr     x1, =smp_mmu
    ldr     x0, [x1, #0]
    msr     mair_el1, x0
    ldr     x0, [x1, #8]
    msr     tcr_el1, x0
    ldr     x0, [x1, #16]
    msr     ttbr0_el1, x0
    isb
    tlbi    vmalle1
    dsb     nsh
    ic      iallu
    dsb     nsh
    isb
    ldr     x0, [x1, #24]
    msr     sctlr_el1, x0
    isb

    mov     x0, x19
    bl      arch_secondary_main
13: wfe
    b       13b

// ── Exception vectors ───────────────────────────────────────────────
// Every entry lands in the same handler: switch to the core's private
// exception stack (the faulting stack may be the problem) and report
// from C.
.macro  VECTOR
    .balign 0x80
    b       exc_common
.endm

.section ".text"
.balign 0x800
vectors:
    VECTOR
    VECTOR
    VECTOR
    VECTOR
    VECTOR
    VECTOR
    VECTOR
    VECTOR
    VECTOR
    VECTOR
    VECTOR
    VECTOR
    VECTOR
    VECTOR
    VECTOR
    VECTOR

exc_common:
    mrs     x1, mpidr_el1
    and     x1, x1, #3
    ldr     x0, =exc_stack_top
    lsl     x1, x1, #13             // 8 KB per core
    sub     x0, x0, x1
    mov     sp, x0
    bl      arch_exception
8:  wfe
    b       8b

// Written by core 0 before it releases the secondary cores; kept in
// .data (not .bss) and cleaned to memory, because the secondaries read
// them with their MMU and caches still off.
.section ".data"
.balign 64
.global smp_hold
smp_hold:
    .quad   0
.balign 64
.global smp_mmu
smp_mmu:
    .quad   0, 0, 0, 0              // MAIR, TCR, TTBR0, SCTLR
.balign 64

.section ".bss"
.balign 16
exc_stack:
    .space  8192 * 4
exc_stack_top:
