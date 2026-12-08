# NB sandbox / toolchain security testing

Hands-on testing of the NB pipeline (`nb/nb_parse.c`, `nb_validate.c`,
`nb_emit_bytecode.c`, `nb_interp.c`, `nb_native.c`). The only isolation
between modules is the per-module bounds checks in the interpreter and in
the native compiler, so a broken check = full machine compromise.

Everything here is self-contained; nothing under `nb/` or any other
shipped file was modified. `nb_interp_patched.c` is a LOCAL copy of
`nb/nb_interp.c` with the two found interpreter bugs guarded, used only
so fuzzing can run past them to look for others. (Both bugs are fixed in
nb/nb_interp.c since; the copy predates memory held in 4 KB granules,
2026-12-03, and no longer builds against nb_interp_priv.h: build the
fuzzers with nb/nb_interp.c.)

## Build

    cd <worktree root>
    # host interpreter pipeline, ASan+UBSan (x86)
    cc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -w -Inb \
       -o tests/security/nb/build/nbrun-asan tests/security/nb/nbrun.c \
       nb/nb_parse.c nb/nb_emit_bytecode.c nb/nb_interp.c nb/nb_native.c -lm
    cc -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -w -Inb \
       -o tests/security/nb/build/fuzz tests/security/nb/fuzz.c \
       nb/nb_parse.c nb/nb_emit_bytecode.c nb/nb_interp.c nb/nb_validate.c nb/nb_native.c -lm

    # fuzzer against the patched interp (ASan halts on memory errors,
    # integer-overflow UB recovers so the run continues)
    cc -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=address \
       -fsanitize-recover=undefined -fno-omit-frame-pointer -w -Inb \
       -o tests/security/nb/build/fuzz_patched tests/security/nb/fuzz.c \
       nb/nb_parse.c nb/nb_emit_bytecode.c tests/security/nb/nb_interp_patched.c \
       nb/nb_validate.c nb/nb_native.c -lm

    # native compiler: AArch64, run under qemu-SYSTEM (virt). NOTE:
    # qemu-aarch64 (user mode) CANNOT run the native code — sync_code()
    # uses dc/ic cache-maintenance ops that qemu-user traps as illegal.
    # Use the picolibc/semihost virt ELF + tools/qemu/virt_run.py instead.
    L=/usr/lib/picolibc/aarch64-linux-gnu/lib
    aarch64-linux-gnu-gcc --specs=/usr/lib/picolibc/aarch64-linux-gnu/picolibc.specs \
      --oslib=semihost -mcpu=cortex-a53 -O2 -w -Inb -Dmain=test_main \
      -T $L/picolibc.ld -Wl,--defsym=__flash=0x40000000 -Wl,--defsym=__flash_size=0x2000000 \
      -Wl,--defsym=__ram=0x42000000 -Wl,--defsym=__ram_size=0x3e000000 \
      -Wl,--defsym=__stack_size=0x800000 \
      -o tests/security/nb/build/nbrun-virt.elf tests/security/nb/nbrun.c \
      nb/nb_parse.c nb/nb_emit_bytecode.c nb/nb_interp.c nb/nb_native.c \
      tests/native/virt_main.c -lm
    # diff_fuzz-virt.elf: same flags, diff_fuzz.c + nb_interp_patched.c

## Tools

- `nbrun.c` — load one module the way the kernel does (parse, strict
  emit, link, header `memory:`/`budget:`), run each zero-arg function
  interpreted and (on AArch64) native, print both, exit 3 if they differ.
  Flags: `-f FN -b BUDGET -m MEMBASE -s STACKCAP -d DEPTH -q`.
- `fuzz.c` — mutation fuzzer over parse→validate→emit→link→interp.
- `diff_fuzz.c` — differential fuzzer: interp vs native, compares trap,
  value, insn count and the whole linear memory. Run as a virt ELF.
- `campaign.sh`, `campaign_patched.sh`, `diff_corpus.sh` — drivers.
- `gen_cases.py` — regenerates `cases/`.

## CONFIRMED FINDINGS (interpreter — the default/shipped backend)

### F1. Block-stack buffer overflow — CRITICAL (sandbox escape)
`nb/nb_interp.c:491` declares `bframe bs[32];`. The `if`/`block`/`loop`
openers (lines 781, 819, 827) do `bs[bsp]... ; bsp++;` with **no bound
check on `bsp`**. 33+ nested, properly-balanced openers write `bs[32]`,
`bs[33]`, … — out-of-bounds writes onto the C stack of
`nb_interp_run_func`, 20 bytes per level, depth bounded only by module
size. Fully attacker-controlled C-stack corruption → arbitrary code
execution at EL1. The validator does NOT stop it: its own block array is
`blocks[64]` and it silently caps deeper nesting with no error, so the
module passes `make check`/modcheck. The native compiler is safe here
(`nb_native.c` guards `csp >= 64`).

- Reproducer: `crashes/blockstack_overflow.nb` (33 nested `loop`s);
  boundary cases `cases/nest_31.nb` (ok), `cases/nest_32.nb` (ok),
  `cases/nest_33.nb` (overflow).
- Show it: `./build/nbrun-asan crashes/blockstack_overflow.nb`
  → `AddressSanitizer: stack-buffer-overflow ... nb_interp.c:828`,
  `index 32 out of bounds for type 'bframe [32]'`.
  On real AArch64: `*** stack smashing detected *** : terminated`
  (`python3 tools/qemu/virt_run.py tests/security/nb/build/nbrun-virt.elf cases/nest33.nb`).

### F2. Negative branch/jump label — OOB read / crash — HIGH
`case 55` (branch) and `case 56` (jump) check only `if (arg >= bsp)`
(lines 841, 859), not `arg < 0`. The 4-byte label is read as signed. A
negative label passes the check, then `target = bsp - 1 - arg` (lines
846, 864) becomes large and `bs[target]` is read far out of bounds →
`pc` set from garbage → SEGV / wild control transfer. The validator only
emits a *warning* (never an error) for a bad label, and `label > n_blocks-1`
is false for a negative label, so there is not even a warning; the module
loads and runs. Native is safe (`nb_native.c` guards `arg < 0`).

- Reproducer: `crashes/branch_negative_label.nb` (`jump -1000`).
- Show it: `./build/nbrun-asan crashes/branch_negative_label.nb`
  → `AddressSanitizer: SEGV ... nb_interp.c:865`.

### F3. (low) UB in interpreter arithmetic / `memcpy(NULL,0)`
UBSan flags signed-overflow in `add`/`sub`/`mul` (`nb_interp.c:578,580`;
the interp relies on 2's-complement wrap, which is UB in C — correct with
`-fwrapv`, which the kernel does not pass) and `memcpy(dst, NULL, 0)` for
an empty function body (`nb_interp.c:238`). Not memory-unsafe as compiled
today, but UB; noted for completeness.

## What held up (no finding)

- **Native vs interpreter differential** (the key sandbox-divergence
  hunt), run on qemu-system virt: ~30,000 mutated program-runs across the
  `modules/tests/test_*.nb` corpus (`diff_fuzz-virt.elf`, seeds 7/11/12/13/99)
  plus all hand cases — **0 divergences, 0 native crashes**. Interp and
  native agree on every trap (incl. OOB load/store traps), value,
  instruction count and full linear memory.
- **Bounds checks** near `memory_size`, `0x10000`, `2^31`, `2^32-1`,
  negative addresses, with `memoff` folding and `mem_base` set to
  `0xfff0`, `0x8000_0000`, `0xffff_fff0` — `cases/bounds.nb`,
  162 load/store variants — both paths trap identically, no wrap-around
  past the buffer. `mem_base` is never set anywhere in the shipped kernel
  (grep: only nb/ and tests/ reference it), so it is inert today.
- **mem_grow then use** old and new addresses, grow in a loop to the
  1024-page cap, negative/zero grow (`cases/grow.nb`) — agree, cap holds.
- **Instruction budget** (both paths): `cases/budget_loop.nb` with
  `-b 5000` traps at 5001 on both; a self-declared huge `// budget:` is
  just the kernel's own knob, not an escape. No way found to spin a core.
- **Deep recursion / operand-stack overflow**: trap cleanly
  (`call depth exceeded`, `stack overflow`) — `cases/recurse.nb`.
- **float↔int** saturation, `INT_MIN/-1`, overflow: agree — `cases/conv.nb`.
- **Out-of-range local/global indices**: both paths range-check; strict
  emit also rejects unknown names.
- **Parse→validate→emit→interp mutation fuzzing**: ~800k mutated inputs
  total (`campaign.sh` 518 seeds × 150k, `campaign_patched.sh` 300k on the
  patched interp). Beyond F1/F2/F3 **no memory-safety crash** in the
  parser, validator, emitter or interpreter.

## Reproduce the campaigns

    bash tests/security/nb/campaign.sh 240 150000          # unpatched, x86
    bash tests/security/nb/campaign_patched.sh 240 300000  # patched, finds NEW mem bugs only
    # native differential (one qemu-system boot, loops internally):
    python3 tools/qemu/virt_run.py --timeout 110 \
      tests/security/nb/build/diff_fuzz-virt.elf -r 11 -n 6000 modules/tests/test_*.nb
