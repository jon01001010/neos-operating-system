# NEos session — single-instance enforcement; perinst arc paused

Picks up from `SESSION_JOURNAL_perinst1.md`. Discussion led to
realizing none of the current apps actually want multi-instance:
calc/clock/sysinfo/repl/etc. are all intrinsically singletons, and
the only real multi-window candidate (a browser) is far enough off
that it doesn't justify the rest of the perinst arc right now.

Decision: keep the iter 1 `mem_base` foundation in place
(memory is cheap, the +mem_base op cost is trivial, and it's there
for the day a browser shows up). Add single-instance enforcement
to the launcher so the existing two-CALCs-share-state footgun is
closed.

Tarball: **`neos-bm-pi3b-single.tar.gz`**.

## What ships

`kernel_main.c` — the launcher's digit handler, before allocating a
new wm slot, calls `find_wm_slot_for_app(sh, new_app_type, ...)`. If
a live instance exists, the launcher focuses it and bails. Otherwise
it proceeds with the normal create-new flow.

```c
int existing_dt = -1;
int existing_wm = find_wm_slot_for_app(sh, new_app_type, &existing_dt);
if (existing_wm >= 0) {
    callN(sh, "wm", "wm_focus", 1, existing_wm, 0,0,0, NULL);
    callN(sh, "winedit", "winedit_set_target",
          1, existing_dt, 0,0,0, NULL);
    printf("[launcher] app_type=%d already open at desktop_slot=%d "
           "— focused\n", new_app_type, existing_dt);
    continue;
}
```

15-line addition, no module changes.

## Verification

Two test paths in QEMU:

### 1. Duplicate launch attempt (`single_dup_blocked.png`)

Boot. Calc is already open at slot 1. Press Ctrl-L 6 (intent: open a
calc). Result:

```
[launcher] press 0=term 1=mon 2=ide 3=help ... (esc=cancel)
[launcher] app_type=6 already open at desktop_slot=1 — focused
```

MON still shows `wins:10` (no new wm slot allocated). Taskbar still
shows 0..9 (no new button). The existing calc is now focused
(taskbar slot 1 highlighted; MON `foc:1`). INSPECT panel jumped to
slot 1 (calc) — confirming the auto-target.

### 2. Close-then-launch (`single_relaunched.png`)

Close calc with Ctrl-D `c`. Now no live calc.
Launch with Ctrl-L 6:

```
[launcher] app_type=6 at desktop_slot=1 wm_slot=1
```

Fresh allocation. The freed slot 1 was reused by
`desktop_register`'s scan-for-free-slot logic, calc reappeared at
the launcher's default geometry (200, 100, 240, 160), and is
focused.

Both invariants hold: dups blocked when live, fresh creation when
not.

## Notes on the perinst arc

iter 1's `mem_base` plumbing stays. It's a no-op until something
sets a non-zero base. The cost on every memory op is `+ prog->mem_base`
(one ARM ADD). Pi 3B has 1 GB RAM; this is in the noise.

When/if a browser (or any other genuinely multi-instance app) is
needed, the path is:
- Mark the app as multi-instance in the kernel
- Allocate a per-slot mem_base (e.g. `slot_id * 4096`) on
  `desktop_register`
- Call `nb_program_set_mem_base(prog, base)` before each per-slot
  dispatch

Foundation already proven by the C unit test (`test_membase.c` from
the perinst1 iteration).

## Files in this tarball

- `kernel_main.c` — launcher's single-instance check
- `*.before-single` backup
- 3 verification PNGs (single_initial, single_dup_blocked,
  single_relaunched)

## Pickup list

- ~~**Per-instance app state**~~ — paused. Foundation in place
  (perinst1), single-instance enforcement closes the footgun.
  Resume when there's a real multi-window app to build (browser).
- **`host_persist BLOCK backend`** — close to ready. EMMC driver
  written, pi_block_dev abstraction exists, init plumbed at boot,
  ramdisk fallback for QEMU. Missing: BLOCK backend variant in
  host_persist + wire it via the existing pi_block_dev. ~200 LOC.
- **EMMC validation on real Pi** — pending hardware.
- **Help text expansion** — cosmetic.
- `text` could be removed from apps[] now that nothing uses it.
