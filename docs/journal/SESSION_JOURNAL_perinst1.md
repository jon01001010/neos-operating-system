# NEos session — per-instance app state, iter 1: foundation

Picks up from `SESSION_JOURNAL_repltext.md`. The user picked
"per-instance memory pages — multi-iter arc, real multi-window."
This is the first iteration of that arc: lay the runtime foundation
without changing any app behavior. Subsequent iterations will use
the foundation to actually give each desktop slot its own
per-instance state.

Tarball: **`neos-bm-pi3b-perinst1.tar.gz`**.

## What this iteration ships

A single change to the NB interpreter: every load/store address gets
offset by a per-program `mem_base` register. Default 0 (current
behavior), settable via a new public API.

Three files touched, all in `src/nb_interp.{c,h}`:
- `struct nb_program` gains a `uint32_t mem_base` field
- All 6 memory opcodes (40=load, 41=store, 42=load8, 43=store8,
  67=fload, 68=fstore) compute `addr = POP() + mem_base` instead of
  just `addr = POP()`. Bounds check still operates on the rebased
  address.
- New API: `nb_program_set_mem_base(prog, base)` and
  `nb_program_get_mem_base(prog)`. Header updated.

That's it. No app changes, no kernel changes, no shell changes. The
default `mem_base = 0` (zero-initialized via calloc when programs
are linked) means all existing behavior is identical.

## Why a no-op refactor

This is the foundation for multi-instance apps. Future iterations
will:
- Allocate per-slot memory regions within each app's 64KB page (e.g.
  slot 0 → [0, 4KB), slot 1 → [4KB, 8KB), etc.)
- Have the kernel call `nb_program_set_mem_base(prog, slot * 4KB)`
  before each tick/setter dispatch
- Apps then read and write to the same offsets they always did, but
  the physical bytes they touch are distinct per slot

Splitting the work this way means **iteration 1 can be verified by
"nothing should change"** — the safest possible foundation. If a
subtle bug crept into the load/store rewrite, regressions surface
immediately at boot. Iteration 2 then adds the slot-allocation +
base-switching machinery, knowing the foundation is sound.

## Verification

### 1. QEMU boot — full desktop unchanged

Boot, snap (`perinst1_initial.png`). All 22 modules load, no
warnings, no failures, all 10 windows render correctly. Identical
to the previous iteration's snapshots — confirms the no-op nature
of the refactor.

### 2. C unit test — base actually shifts addresses

A small C harness (test_membase.c, included in the tarball) creates
a fresh nb_program, writes 42 at offset 0 with base=0, switches to
base=1024 and writes 99 at offset 0, then proves both values
coexist:

```
Test 1: base=0 write 42, read back 42 (expect 42) OK
Test 2: base=1024 read at offset 0 = 99 (expect 99) OK
Test 3: base=0 read at offset 0 = 42 (expect 42) OK
```

Test 1 confirms base=0 is normal behavior. Test 2 confirms a write
at base=1024 lands at physical offset 1024 (not 0). Test 3
confirms the original write at physical 0 is still there — the two
regions don't overlap. **The mechanism works.**

This unit test will go into the regression set going forward.

## What's NOT in this iteration

- No app sees a non-zero base yet
- No per-slot memory allocation
- No way for the kernel to associate slots with bases
- No app rewritten to use multi-instance state
- No multi-instance launcher

All of those are iteration 2+.

## Files in this tarball

- `src/nb_interp.c` — `mem_base` field + 6 opcodes patched + setter/getter
- `src/nb_interp.h` — declarations for the new API
- `*.before-perinst1` backups
- 1 verification PNG (perinst1_initial.png)
- 1 unit test (test_membase.c)

## Pickup next session — iteration 2 of the arc

The next step makes one app actually multi-instance. Plan:

1. **Pick a victim**: calc is the obvious choice — small, isolated
   state (~32 bytes), used as the multi-instance demo before.
2. **Allocate a slot region table** in the kernel. Each desktop slot
   that's allocated to a "multi-instance-capable" app gets a
   dedicated mem_base (e.g. `slot_id * 4096`). 16 slots × 4KB =
   64KB total — fits in the existing 1-page memory.
3. **Wire base switching**: in the per-app dispatch loop, before
   calling any setter / tick / handler on a multi-instance app,
   `nb_program_set_mem_base(prog, region_base_for_slot)`.
4. **Verify**: open two calc windows. Type different math in each.
   Each should preserve its own state.

This will surface what other state apps assume is "global" — labels,
caches that only need to be set once, etc. We may need to add an
`app_init_global` vs `app_init_instance` distinction, or have the
init function detect "first time" via base=0 magic. We'll see.

## Pickup list

- ~~**Per-instance app state — foundation**~~ ✓ Done. Iter 2 is
  to demo multi-instance calc.
- **Help text expansion** — cosmetic.
- EMMC validation, host_persist BLOCK backend — hardware pending.
- `text` could be removed from apps[] now that nothing uses it
  (decided to keep for now, harmless).
