# NEos session — z-order: newly-launched windows sit on top

Picks up from `SESSION_JOURNAL_launcher.md`. The user noticed in the
launcher screenshot that the freshly-launched calc was sitting
*behind* the older windows. The launcher had created the slot and
focused it, wm_open had given it the highest z, but the screen still
showed it at the back. This fixes that.

Tarball: **`neos-bm-pi3b-zorder.tar.gz`**.

## What was wrong

Two-stage rendering, only one of which respected z:

1. **`desktop_tick` → `wm_draw_frames`** drew every window's chrome
   (title bar + body rect + outline) in z-order. Lowest-z first,
   highest-z last. Correct.
2. **Kernel iteration over desktop slots** drew each app's actual
   *content* (calc keypad, monitor numbers, help text, …) in
   slot-index order. Slot 0 first, slot N-1 last.

When you launched a new calc into freed slot 1, its chrome got drawn
on top (z-order said "z=highest, draw last") but its body got drawn
in slot-index order: slot 1 came BEFORE slots 2..8. So the chrome was
on top of monitor's chrome, but monitor's *content* was painted on
top of calc's *content*. Result: the calc title bar peeked through
but the keypad was hidden.

## The fix

Two coordinated changes, no new modules:

### `shell_wm.c` — new accessor

Added `wm_get_z(id) -> i32`. Reads the z field at slot offset 20
(the same field `wm_open` and `wm_focus` already write to). Returns
0 for non-allocated slots.

### `kernel_main.c` — z-ordered iteration

Before the per-app dispatch switch, gather all (desktop_slot, z) pairs
for visible+allocated slots and insertion-sort them by z. Then walk
them lowest-z to highest-z dispatching each app's tick. With MAX=16
slots an O(n²) sort is fine.

The z is read from each desktop slot's `wm_slot` field — desktop
slot S maps to wm slot W, and z lives on the wm side. wm_get_z(W)
is the source of truth.

```c
int sorted_slots[32];
int sorted_z[32];
int n_sorted = 0;
for (int s = 0; s < n_slots_iter; s++) {
    if (!alloc(s) || !visible(s)) continue;
    int wms = desktop_get_wm_slot(s);
    int z   = wm_get_z(wms);
    /* insertion-sort by z ascending */
    int ins = n_sorted;
    while (ins > 0 && sorted_z[ins-1] > z) {
        sorted_slots[ins] = sorted_slots[ins-1];
        sorted_z[ins]     = sorted_z[ins-1];
        ins--;
    }
    sorted_slots[ins] = s;
    sorted_z[ins]     = z;
    n_sorted++;
}
for (int idx = 0; idx < n_sorted; idx++) {
    int s = sorted_slots[idx];
    /* fetch geometry, dispatch by app_type … */
}
```

The dispatch switch (term/mon/ide/help/winedit/clock/calc/bg/si/repl)
is unchanged from the previous iteration — only the iteration order
changed.

## Verification (in QEMU)

Photos in this tarball:

- **`zorder_initial.png`** — clean boot. Layout matches the previous
  iteration; initial z-order is registration order.
- Close calc, then launcher → new calc:
- **`zorder_new_calc.png`** — first snap, taken before the launcher
  applied — shows the closed state (slot 1 vis 0, wins:9). Race
  with screenshot timing.
- **`zorder_new_calc2.png`** — second snap a moment later: **CALC
  title bar AND keypad are sitting on top of MON, NEos, MEM 3, ACT 5
  area**. The "0-9 +-*" line clearly overlays on top of MEM 3.
  Z-ordering working.
- **`zorder_mon_top.png`** — Ctrl-B (focus monitor): MON's stats
  paint over the left edge of CALC's body. wm_focus bumped MON's z;
  the kernel iteration walked it last; it covers calc.
- **`zorder_calc_top_again.png`** — Ctrl-F (focus calc): calc's
  keypad once again paints over MEM 3 / scratch_pad. Reverse of the
  above.

The basic property holds: whichever window was most recently focused
(or opened) sits on top, both its chrome AND its body content.

## Side notes

### Memdump's old z-order workaround is now redundant
The previous comment in kernel_main.c said:

> Memdump overlay … Drawn AFTER REPL because the memdump window's
> bottom edge (y=315) overlaps REPL's top region (y=260..330) in the
> right column (x=260..390). Drawing last means memdump paints on
> top of REPL in that region.

That hack worked because the iteration was slot-order. With z-order,
focusing memdump (if it had a focus shortcut) would naturally bump it
to the top. As it stands, memdump isn't in a desktop slot at all —
it's drawn separately at a fixed position after the loop, so this
note is moot for the *iteration* but the overlap behavior is
unchanged.

### Sort buffer size
`sorted_slots[32]` and `sorted_z[32]` are sized at 2× MAX=16 just to
have headroom. Realistic max is 16 (every desktop slot allocated and
visible). No spill risk.

### Performance
Per frame: up to 16 × 16 / 2 = 128 comparisons in the insertion
sort. Negligible compared to the per-frame `host_draw_*` calls.

## Files in this tarball

- `src/shell_wm.c` — `wm_get_z` added; `*.before-zorder` backup
- `kernel_main.c` — z-ordered iteration; `*.before-zorder` backup
- 5 verification PNGs (zorder_initial, _new_calc, _new_calc2,
  _mon_top, _calc_top_again)

## Pickup next session

Fully unchanged from previous list except:

- ~~**WM z-order** — so memdump-over-REPL fix isn't tick-order
  dependent.~~ ✓ Done. Tick order now follows wm_focus / wm_open
  ordering.
- **Fix winedit `app_label` for app_types 4..10** (still pending,
  cosmetic).
- **Winedit skip-alloc=0 in `[`/`]` navigation** (still pending).
- **shell_repl → text decoupling** (still pending).
- **Help in focus rotation** (still pending).
- **Ctrl-F focus** currently maps to the BOOT-time `slot_calc` wm
  slot. After close+launcher the new calc happened to land back on
  the same wm slot, so Ctrl-F still works. If multiple close/launch
  cycles drift the wm slot, Ctrl-F could end up focusing the wrong
  thing — the focus shortcuts should track app_type, not boot wm
  slot. Filed as follow-up.
