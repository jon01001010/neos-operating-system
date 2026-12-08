# Module-CPU

A CPU implemented as 12 .nb modules running on NEos.

## Round 1: ISA complete ✓

The CPU has subroutines, conditional branches, flags, multiplication,
division, bitwise ops, stack push/pop, and 16-bit immediate addresses.

## Round 2: text assembly → bytecode ✓

`cpu_asm.js` (off-device) reads assembly text and emits a `.nb` module
that, at init, writes the bytecode into module memory. Drop-in
replacement for hand-encoded `cpu_mem.nb`.

```sh
node cpu_asm.js --module=cpu_mem factorial.asm > factorial.nb
mcopy -i sd.img factorial.nb ::modules/cpu_mem.nb
```

Verified live: `factorial(6) = 720` from assembled text.

## Round 3: observability ✓

Four new modules:

- **cpu_trace.nb** — ring buffer recording (pc, opcode) per executed
  instruction. 256-entry capacity, wraps.
- **cpu_breakpoint.nb** — list of PC addresses that pause execution.
  8 slots. cpu_bp_check returns 1 when a match hits the current PC.
- **cpu_step.nb** — single-step driver. Calls cpu_exec_step once per
  call. Lets external code drive the CPU manually.
- **cpu_debug.nb** — dumps trace + register state via host_print.
  Marker 0xDEAD (57005) before trace, 0xBEEF (48879) before regs.

cpu_exec hooks: at the top of cpu_exec_step, capture PC, cpu_bp_check
returns 1 → return 0 (halt without advancing). After fetch:
cpu_trace_record(pc, op).

Verified live: free run dumps ~120 trace entries + final r1=720.
Breakpoint at PC=5 (PRT r1) pauses execution with r1=720 ready but
never printed.

## Round 4: reentrant via cpu_ctl.nb ✓

The CPU is now a **library** — boot does nothing, external callers
drive it via cpu_ctl's API:

```
cpu_ctl_reset()        // zero regs, flags, stack, fetch, trace
cpu_ctl_run()          // run until HALT or BP. Returns 0=HALT, 1=BP
cpu_ctl_run_n(N)       // run up to N steps. Returns 0=HALT, 1=BP, 2=limit
cpu_ctl_step_one()     // one instruction (latches HALTED on halt)
cpu_ctl_get_pc()       // current PC
cpu_ctl_set_pc(v)      // jump
cpu_ctl_get_reg(i)     // read register
cpu_ctl_set_reg(i, v)  // write register
cpu_ctl_get_flag(i)    // 0=Z, 1=N, 2=C
cpu_ctl_is_halted()    // last run ended in HALT
```

Three demo callers prove the API:

- **cpu_zzz_demo.nb**: one run, dump trace + regs.
- **cpu_zzz_twice.nb**: three back-to-back runs with reset between.
  Output: `720, 720, 720` — reentrant ✓
- **cpu_zzz_bounded.nb**: run 10 cycles, inspect state, repeat. Pattern
  a UI frame loop would use. 5 batches of cycle-limit returns (rc=2)
  then HALT (rc=0). Cycle bounding ✓

## Round 5: desktop app via cpu_view.nb ✓

**cpu_view.nb** declares itself as a NEos app with Cas9 headers:

```
// app-type: 14
// app-size: 220 150
// app-shortcut: 7
// init: cpu_view_init
// tick: cpu_view_tick
// set_pos: cpu_view_set_pos
// set_size: cpu_view_set_size
```

The kernel discovers the app at module load:

```
[appreg] 14 apps discovered from headers:
  app=14 name=cpu_view     geom=(-1,-1,220,150) shortcut=0x07
```

Each tick:
1. If CPU not halted, `cpu_ctl_step_one()`
2. Increment cycle counter
3. Draw light-gray window background
4. Draw blue title bar with PC + cycle counter
5. Draw 4×2 register grid (each cell shows reg value)
6. Draw red/green status bar at bottom based on `is_halted`

**Verified live**: boot log shows tick markers (0xC0DE / 49374) firing
every 20 cycles, with cycle/PC/r1 advancing each time:

```
49374  20   7   0     ← cycle 20, PC=7, r1=0 (early fact recursion)
49374  40  21   2     ← cycle 40, PC=21, r1=2 (mid recursion, 1×2 done)
720                   ← PRT r1 fires near cycle 59
                      ← HALT latches; further markers suppressed
```

The CPU advancing one instruction per desktop frame is exactly the
embedded-emulator pattern from Round 4's bounded demo, but driven
by the desktop's frame loop instead of an explicit batch caller.

**A subtle bug Round 5 caught**: `cpu_ctl_step_one` was not latching
the HALTED flag — only `cpu_ctl_run` did. So after the program halted
during stepping, the next tick would happily fetch past the HALT byte
into the next instruction's bytes. Fixed: step_one now sets HALTED
on rc=1 (unless the cause is a breakpoint, in which case the caller
might want to clear and resume).

**qemu raspi3b limitation**: the HDMI framebuffer at 0x3c100000 isn't
surfaced to qemu's `-display vnc` output, so we can't capture a
screenshot of the rendered window. The visual rendering is verified
indirectly via probe timings (per-app loop = 30085 us) and the cycle
markers above. Real Pi hardware would display the window normally.

A new module `cpu_zzz_autoopen.nb` calls `launcher_open_app(14)` at
init to open cpu_view automatically — useful for boot demos. The
desktop's session-restore also remembers cpu_view from previous
boots and re-launches it on its own.

## Modules

```
cpu_regs.nb   — 8-register file (3 exports)
cpu_mem.nb    — 256-byte program memory + init populates the test program (2)
cpu_alu.nb    — add, sub, mul, div, mod, and, or, xor, shl, shr (10)
cpu_fetch.nb  — PC + fetch_next + fetch_next16 (5)
cpu_stack.nb  — push, pop, peek, sp (5)
cpu_flags.nb  — Z, N, C, V flag state (7)
cpu_exec.nb   — decode + execute one instruction across full ISA (1)
cpu_zzz.nb    — main run loop (named with z's for init-order) (1)
```

34 exports across 8 modules.

## Instruction set (16 opcodes, 1–4 bytes each)

```
0x0       HALT                 1 byte
0x1|r     LDI r, imm8          2 bytes
0x2|r     MOV r, rs            2 bytes
0x3|r     ADD r, rs            2 bytes
0x4|r     SUB r, rs            2 bytes
0x5|r     PRT r                1 byte
0x6       JMP imm16            3 bytes
0x7|r     JNZ r, imm16         3 bytes
0x8       CALL imm16           3 bytes
0x9       RET                  1 byte
0xA|r     PUSH r               1 byte
0xB|r     POP r                1 byte
0xC|r     ALU2 r, rs, sub      3 bytes (sub: 0=MUL 1=DIV 2=MOD 3=AND 4=OR 5=XOR 6=SHL 7=SHR)
0xD|r     CMP r, rs            2 bytes (sets ZNCV)
0xE0      Jcc imm16            4 bytes (cc: 0=EQ 1=NE 2=LT 3=GT 4=LE 5=GE)
0xF|r     MEM r, addr16, sub   4 bytes (sub: 0=LOAD 1=STORE)
```

## Test program: factorial(6)

```
main:
0:    LDI r0, 6           10 06
2:    CALL fact (10)      80 0A 00
5:    PRT r1              51
6:    HALT                00

fact:                                    ; addr 10
10:   LDI r2, 1           12 01
12:   CMP r0, r2          D0 02
14:   Jcc LE, ret_one(31) E0 04 1F 00
18:   PUSH r0             A0
19:   SUB r0, r2          40 02
21:   CALL fact (10)      80 0A 00
24:   POP r0              B0
25:   ALU2 r1, r0, MUL    C1 00 00
28:   RET                 90

ret_one:                                 ; addr 31
31:   LDI r1, 1           11 01
33:   RET                 90
```

Six recursive calls. Stack saves n across each. Multiplication accumulates
1*2*3*4*5*6 = 720 on the way back up.

## Boot log

```
[sdload]   cpu_regs ... ok
[sdload]   cpu_mem ... ok
[sdload]   cpu_alu ... ok
[sdload]   cpu_fetch ... ok
[sdload]   cpu_stack ... ok
[sdload]   cpu_flags ... ok
[sdload]   cpu_exec ... ok
[sdload]   cpu_zzz ... ok
[sdload] 8/8 modules loaded from SD

init:
720
  inited 6 modules
```

## Round 6: alternate ISA via cpu_exec_6502.nb ✓

**The ISA is editable.** Swap `cpu_exec.nb` for `cpu_exec_6502.nb` and the
same regs/mem/stack/flags substrate runs **6502 machine code**.

Implemented subset of the MOS 6502 instruction set (~30 distinct ops,
~50 opcode bytes):

- **Load/Store**: LDA, LDX, LDY, STA, STX, STY (immediate + zero-page)
- **Transfer**: TAX, TAY, TXA, TYA
- **Inc/Dec**: INX, INY, DEX, DEY
- **Arithmetic**: ADC (immediate + zp), SBC, CLC, SEC
- **Logical**: AND, ORA, EOR (immediate)
- **Compare**: CMP, CPX, CPY (immediate)
- **Branches**: BEQ, BNE, BCS, BCC, BMI, BPL (signed 8-bit relative)
- **Jumps**: JMP abs, JSR abs, RTS
- **Stack**: PHA, PLA
- **Other**: NOP, BRK (halt)

Register mapping into our 8-reg file: r0=A, r1=X, r2=Y, r3=SP, r4-r7
reserved.

Test program (sum 1..10 = 55) in `cpu_mem_6502.nb`:

```
0:   A9 00       LDA #0       ; A = 0 (sum)
2:   A2 01       LDX #1       ; X = 1 (counter)
4:   18          CLC          ; loop:
5:   86 00       STX $00      ; mem[0] = X
7:   65 00       ADC $00      ; A += mem[0]
9:   E8          INX          ; X++
10:  E0 0B       CPX #11      ; compare
12:  D0 F6       BNE -10      ; back to loop
14:  00          BRK          ; halt
```

**Verified live on NEos**:

```
6502   ← marker
0      ← cpu_ctl_run rc = HALT
55     ← A = sum(1..10)
11     ← X = loop counter at end
```

Same output from nbrun.js, the test suite, and the device boot.

**What changed for Round 6**: one file. `cpu_exec_6502.nb`. Everything
else — regs, mem, stack, flags, trace, breakpoint, ctl, debug — reused
unchanged. The 6502 isn't a different CPU; it's the same CPU substrate
with a different decode module.

The point isn't running 6502 specifically. The point is **the decoder
is one module among many, swappable like any other.** Could equally
be RISC-V, MIPS, AVR, custom. The substrate doesn't know what ISA it's
running. The substrate doesn't even know it's running a CPU.

## What's next

Rounds 1+2+3+4+5+6 done. Future directions:

- **More ISAs**: cpu_exec_riscv.nb (32 regs needed; might require reg
  file rework), cpu_exec_avr.nb (8-bit AVR), cpu_exec_chip8.nb (CHIP-8
  is trivially small and many existing programs exist).
- **Round 7 — dataflow**: no fetch-decode-execute. Modules are nodes,
  data flows on completion. This is the phase-3 move from the original
  philosophical framing.
- **JS targeting**: pars2cpuasm.js so JS programs lower to the
  module-CPU's bytecode. JS runs on our emulator.
- **nb2verilog**: existing emitter, mostly untested. Take a module-CPU
  module to FPGA fabric.

