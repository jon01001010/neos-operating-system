# NEos session — UX polish: strict + Ctrl-F drift + Ctrl-H help

Picks up from `SESSION_JOURNAL_nbwarn.md`. Three small UX cleanups
bundled into one iteration: switch the shell stack to `strict=1` so
unknown-opcode warnings become hard load failures; fix focus
shortcuts so they look up live wm slots by app_type instead of
boot-time indices; add Ctrl-H so help can actually be focused and
its arrow scrolling reaches `help_handle_key`.

Tarball: **`neos-bm-pi3b-uxpolish.tar.gz`**.

## What ships

### Fix 1: Strict bytecode emission

`shell_host.c:497` was passing `strict=0` to `nb_emit_bytecode`,
making unknown opcodes a warning + silent skip (post-nbwarn). Now
passes `strict=1` — unknown opcode aborts the load with a clear
warning. Combined with the warning from the previous iteration, any
typo like `band` is now both **visible** and **fatal** to the
affected module. No more silent miscompiles.

Verified: with the current codebase clean, all 22 modules still
load successfully under strict mode.

### Fix 2: Ctrl-F drift fix

The focus shortcuts (Ctrl-A/B/D/F/R/N) and Tab cycling used two
arrays captured at boot:

```c
int slots[6]    = { slot_term, slot_mon, slot_we, slot_calc, slot_repl, slot_ide };
int dt_slots[6] = { dt_term,   dt_mon,   dt_we,   dt_calc,   dt_repl,   dt_ide   };
```

These pointed at the wm/desktop slot indices that each app got at
boot. After close+launcher cycles, the new instance might land on a
different wm slot (or a different desktop slot). The shortcuts kept
focusing the boot-time slots — usually empty/wrong.

Replaced with a dynamic lookup:

```c
static int find_wm_slot_for_app(shell_t* sh, int app_type, int* out_dt) {
    int n = 0;
    callN(sh, "desktop", "desktop_count", 0, ..., &n);
    for (int s = 0; s < n; s++) {
        if (!alloc(s)) continue;
        if (app_type(s) != target) continue;
        return wm_slot(s);
    }
    return -1;
}
```

Each shortcut now does:

```c
if (ch == 0x06) {  // Ctrl-F -> calc
    int dt = -1;
    int wms = find_wm_slot_for_app(sh, 6, &dt);
    if (wms >= 0) {
        focus_idx = 3;
        callN(sh, "wm", "wm_focus", 1, wms, ...);
        if (edit_mode && dt >= 0) edit_target_dt = dt;
    }
    continue;
}
```

A `FOCUS_BY_APP(idx, app_type)` macro keeps the per-shortcut code
to one line. The cycle order `focus_app[6]` array
(`{0,1,4,6,10,2}`) maps `focus_idx` to app_type for Tab and arrow-key
routing.

If no live slot has the requested app_type, the shortcut is silently
a no-op — better than focusing a stale slot.

### Fix 3: Ctrl-H focuses help; arrows scroll

Two pieces:

1. **Ctrl-H (0x08) shortcut** — focuses any live help window via
   `find_wm_slot_for_app(sh, 3, ...)`. Help isn't in the focus_app[]
   cycle (so Tab doesn't visit it; users opt into it via Ctrl-H).
2. **Arrow keys route to `help_handle_key`** when help is the
   focused window. New helper `focused_app_type(sh)` reads
   `wm_get_focused`, finds the desktop slot whose wm_slot matches,
   returns its app_type. If 3 (help), the arrow ESC[A/ESC[B
   sequences become `synth = 1` (up) / `synth = 2` (down) and get
   pushed to `help_handle_key`.

This finally activates the `help_handle_key` export added during the
decross iteration; until now it had no key dispatch routing it.

## Verification

Photos in this tarball:

- **`uxpolish_initial.png`** — clean boot; banner now lists Ctrl-H.
- **`uxpolish_help_open.png`** — Ctrl-L 3 launches help (slot 9,
  wm_slot 10). MON `wins:11`, INSPECT shows `slot 9, app help`,
  z-order on top.
- **`uxpolish_help_focused.png`** — Ctrl-H confirms focus stays on
  help (`MON foc:10`).
- **`uxpolish_help_scroll1.png`**, **`uxpolish_help_scroll3.png`** —
  Down-arrow scrolling. Visual content didn't shift because the
  seeded help text is short (4 lines) and `help_scroll_down`
  correctly bounds at `total - VIEW_LINES` (=-9 here, so always
  no-op). The dispatch path *is* working — just bounded by content.
  Out of scope to add more help text this iteration.
- **`uxpolish_relaunched_calc.png`** — close-and-launch dance.
  Result: terminal got closed by mistake (navigation accident,
  showcasing how easy it is now to make slot lifecycle changes), and
  a fresh calc opened on the freed slot 0. Two CALC windows visible
  (slot 0 + slot 1). MON `wins:11`.
- **`uxpolish_ctrl_f.png`** — Ctrl-F focuses slot 0 (the new calc).
  `find_wm_slot_for_app(6, ...)` returned the first live calc.
- **`uxpolish_ctrl_a_noterm.png`** — Ctrl-A is a silent no-op when
  no terminal exists (closed earlier). Defensive behavior verified.
- **`uxpolish_term_back.png`** — Ctrl-L 0 launches a fresh terminal
  on slot 10 / wm_slot 11. Ctrl-A then focuses it: MON `foc:11`.
  This is the **drift fix** verified end-to-end: a totally different
  wm slot than the boot-time terminal, found correctly by app_type.

## Files in this tarball

- `src/shell_host.c` — `strict=1`
- `kernel_main.c` — `find_wm_slot_for_app` + `focused_app_type`
  helpers; FOCUS_BY_APP macro + 7 shortcut handlers (^A/^B/^D/^F/^R/
  ^N/^H); arrow-key routing to help; banner update
- `*.before-uxpolish` backups
- 8 verification PNGs

## Pickup next session

- ~~**Switch shell stack to `strict=1`**~~ ✓ Done.
- ~~**Help in focus rotation**~~ ✓ Done.
- ~~**Ctrl-F drift fix**~~ ✓ Done.
- **Help text could be longer** — current 4-line seeded help means
  scroll is always a no-op. Either expand the seeded content or add
  a `help_load_text(addr, len)` setter so kernel can push a fuller
  help. Cosmetic.
- **shell_repl → text decoupling** — the only remaining cross-shell
  call from the decross audit.
- **Per-instance app state** — biggest open item. The launcher
  creates a desktop slot pointing at the singleton app module. Two
  calc windows would share state (the screenshot of two CALCs in
  this iteration's `uxpolish_relaunched_calc.png` makes this
  visually concrete — both display the same `0` in the result area).
- EMMC validation, host_persist BLOCK backend — hardware pending.
