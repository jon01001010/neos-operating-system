# NEos session — real close: slots fully freed and reusable

Picks up from `SESSION_JOURNAL_decross.md`. The user said "can we
clean up the desktop next, only need the windows needed open at any
one time" → "Real close — close fully frees the slot; reopens
allocate fresh."

Tarball: **`neos-bm-pi3b-real-close.tar.gz`**.

## Problem

Before this iteration, `desktop_close(id)` only set the slot's
`visible=0` and called `wm_close`. The desktop slot itself stayed
allocated forever — `desktop_count` never decreased, the alloc flag
was set on register and never cleared, and there was no way to truly
free a slot. Closing a window was indistinguishable from minimizing
it.

In addition, the kernel's per-app dispatch (added in the previous
iteration) used hard-coded `dt_term`/`dt_mon`/`dt_ide`/etc. variables
captured at boot time. These would have referenced wrong slots if any
app had ever been freed — the dispatch couldn't safely run with a
dynamic slot table.

## Design

Two coordinated changes:

### Desktop module: real free + free-slot reuse

The alloc flag at offset 28 of each slot becomes the **source of
truth** for "this slot is in use":

- `desktop_close(id)`: clears the alloc flag, sets `visible=0`,
  and calls `wm_close`. Geometry and app_type are kept as a tombstone
  so the slot can later be resurrected at the same screen position.
- `desktop_register(app_type, wm_slot, x, y, w, h)`: scans
  `0..n_slots-1` for a slot with `alloc=0`. If found, reuses that
  slot id. Otherwise bumps the high-water-mark `n_slots` and uses a
  fresh id. Either way the new app gets stable, deterministic id.
- `desktop_open(id)`: resurrects a closed slot — calls `wm_open`,
  sets `visible=1`, sets `alloc=1`. Stored geometry from the close is
  the position the new wm slot opens at.
- New: `desktop_get_alloc(id) -> i32` accessor for the kernel's
  iteration loop.

`desktop_count` still returns the high-water-mark (n_slots), preserving
stable slot IDs. The kernel's iteration uses
`desktop_get_alloc` to skip holes.

### Kernel: iteration-driven dispatch by app_type

All hard-coded `dt_term`/`dt_mon`/etc. dispatch blocks (~190 lines)
collapsed into one iteration loop:

```c
for (int s = 0; s < desktop_count; s++) {
    if (!desktop_get_alloc(s))   continue;
    if (!desktop_get_visible(s)) continue;
    int app = desktop_get_app_type(s);
    /* fetch x/y/w/h */
    switch (app) {
        case 0: term;  case 1: mon (with wm push);
        case 2: ide;   case 3: help;
        case 4: winedit (push state + drain pending);
        case 5: clock; case 6: calc;
        case 7: bargraph; case 8: sysinfo;
        case 10: repl;
        default: ignore;
    }
}
/* taskbar drawn last, on top */
```

The dispatch now naturally respects close/open lifecycle. Closing a
window stops it from being ticked. Opening it (via `desktop_open` or
`desktop_register` reusing a free slot) immediately starts ticking it.
No stale-pointer concerns.

`dt_term`/`dt_mon`/etc. variables remain only for boot-time uses
(initial winedit target, the focus-rotation `dt_slots[6]` array used
by Tab). They're no longer load-bearing for dispatch.

## Numbers

- 4 functions in `shell_desktop.c` rewritten/extended:
  `desktop_register`, `desktop_close`, `desktop_open`, plus new
  `desktop_get_alloc`
- Desktop public API gained 1 export (`desktop_get_alloc`)
- `kernel_main.c`: ~280-line block of 9 hard-coded dispatch blocks
  collapsed into a single ~150-line iteration loop
- 0 new errors, 0 new warnings on validate

## Verification (in QEMU)

Photos in this tarball:

- `realclose_initial.png` — clean boot, all 9 slots, MON `wins:10`,
  taskbar 0..9
- `realclose_pre.png` — Ctrl-D focuses winedit, `]` advances target to
  slot 1 (calc); INSPECT shows `slot 1 vis 1`
- `realclose_after.png` — `c` closes slot 1:
  - calc rectangle gone from screen
  - MON `wins:9` (down from 10)
  - taskbar buttons: 0, 2, 3, 4, 5, 6, 7, 8 (no 1)
  - INSPECT shows `slot 1 vis 0` (tombstone preserved)
- `realclose_resurrect.png` — `o` resurrects slot 1:
  - calc reappears at original x=10, y=75 geometry
  - MON `wins:10` (back to 10)
  - taskbar grows back, slot 1 button focused (highlighted blue)
  - INSPECT `vis 1`

The full path executed for the close/reopen lifecycle:

1. `c` key arrives → kernel pushes to winedit_handle_key
2. winedit posts pending op=5 (close), arg0=1
3. After winedit_tick, kernel reads pending → calls
   `desktop_close(1)`
4. desktop sets alloc=0, visible=0, calls `wm_close(wms)`
5. wm clears its slot, decrements wm_count from 10 to 9
6. Next frame: kernel iteration sees `desktop_get_alloc(1)=0`, skips
   it. Calc no longer ticked.
7. Kernel rebuilds taskbar's alloc_mask from `wm_is_alloc` — slot 1
   bit cleared → taskbar shrinks
8. `o` posts pending op=6 (open), arg0=1
9. desktop_open: stored x/y/w/h still valid → wm_open succeeds, alloc
   and visible set back to 1, new wm_slot recorded
10. Next frame iteration finds slot 1 alloc=1 visible=1 → ticks calc
    again

Every step goes through the kernel. Same architectural property as
last iteration.

## Known issues / scope notes

- **Winedit `[`/`]` doesn't skip closed slots.** After `c`, the
  inspector still shows the closed slot 1 as the target. That's
  arguably good (lets you press `o` to resurrect), but means
  navigation cycles through holes too. A small follow-up: have
  winedit's [ / ] skip alloc=0 slots when alloc state is pushed in.
  Not done this iteration to keep the change focused.

- **No launcher.** `desktop_register` correctly reuses freed slots
  and `desktop_close` truly frees them, but there's currently no UI
  to register a new app on a freed slot. This is what enables the
  "only the windows you need open" final state — it just needs a
  launcher, which is a separate iteration. The primitive (`register`)
  is ready.

- **wm_focus drifts on resurrect.** When `desktop_open` calls
  `wm_open`, wm focuses the new slot. The kernel's `focus_idx` for
  Tab rotation is stale — Tab still cycles to whatever was focused
  before. Pre-existing wm_open behavior, not a regression.

- **Help in focus rotation.** Inherited TODO from previous iteration —
  help has `help_handle_key` but the kernel doesn't route keys to it
  because help isn't focusable via Ctrl-* shortcuts.

## Files in this tarball

- `src/shell_desktop.c` — register/close/open/get_alloc updated
- `kernel_main.c` — iteration-driven dispatch replacing 9 hard-coded
  blocks
- 4 verification PNGs (realclose_initial, _pre, _after, _resurrect)
- `*.before-real-close` backup files

## Pickup next session

- **Launcher UI** — now that close fully frees slots, build a "new
  app" UI. Could be: Ctrl-L brings up a slot picker; or right-click
  taskbar to add; or a `new <app_type>` terminal command.
- **Winedit skip-alloc-0 navigation** — small follow-up so [/] only
  cycles through live slots. Will need alloc state pushed via
  winedit_set_slot_state's signature (or a separate setter).
- **shell_repl → text decoupling** — still the one remaining
  cross-shell call from previous audit.
- **EMMC validation on hardware** — pending physical Pi.
- **`host_persist` BLOCK backend** — once EMMC confirmed.
- **Help in focus rotation** — so help_handle_key actually receives keys.
- **WM z-order** — so memdump-over-REPL fix isn't tick-order-dependent.
- Misc smaller items unchanged.
