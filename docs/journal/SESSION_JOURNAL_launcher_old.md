# NEos session — launcher: spawn windows on freed slots

Picks up from `SESSION_JOURNAL_real_close.md`. With real close in
place, the natural next step was a launcher: a way to put a new
window onto the freed slot table.

Tarball: **`neos-bm-pi3b-launcher.tar.gz`**.

## What ships

A two-keystroke launcher in the kernel:

- **Ctrl-L** — print picker prompt to UART, set `launcher_pending = 1`
- **digit (next keystroke)** — register a new app on the next available
  desktop slot at default geometry. Anything other than 0..9 cancels.
- **Esc** — cancels (Esc resets esc_state too, but that's harmless here)

The picker maps digits to app_types:
```
0=terminal  1=monitor  2=ide       3=help     4=winedit
5=clock     6=calc     7=bargraph  8=sysinfo  9=repl
```
(9 is the digit-friendly mapping for the actual app_type=10.)

Default geometry is `(x=200, y=100, w=240, h=160)` — roughly center,
out of the way of the always-visible chrome.

The launcher uses `desktop_register` from the previous iteration,
which now scans for free slots before bumping the high-water-mark.
That means closing slot N and launching a new app picks up slot N
again — verified in the photos.

## Implementation

`kernel_main.c` only — no module changes. ~50 lines added:

```c
int launcher_pending = 0;       /* state across UART chars */

/* In the key dispatch path: */
if (ch == 0x0C) {               /* Ctrl-L */
    launcher_pending = 1;
    printf("[launcher] press 0=term 1=mon ... (esc=cancel)\n");
    continue;
}

if (launcher_pending) {
    launcher_pending = 0;
    if (ch >= '0' && ch <= '9') {
        int new_app_type = (ch - '0' == 9) ? 10 : (ch - '0');
        int nx=200, ny=100, nw=240, nh=160;
        int new_wm = -1;
        callN(sh, "wm", "wm_open", 4, nx, ny, nw, nh, &new_wm);
        if (new_wm < 0) { /* error */ continue; }
        wasm_val a6[6]; /* ... */
        shell_call(sh, "desktop", "desktop_register", a6, 6, &rv);
        int new_dt = rv.v.i32;
        if (new_dt < 0) {
            /* desktop slot table full — back out the wm slot */
            callN(sh, "wm", "wm_close", 1, new_wm, 0,0,0, NULL);
            continue;
        }
        callN(sh, "wm", "wm_focus", 1, new_wm, 0,0,0, NULL);
        callN(sh, "winedit", "winedit_set_target",
              1, new_dt, 0,0,0, NULL);
        printf("[launcher] new app_type=%d at desktop_slot=%d ...\n", ...);
    } else {
        printf("[launcher] cancelled\n");
    }
    continue;
}
```

The launch is "all-or-nothing": if `desktop_register` fails (table at
MAX), the wm slot is closed back so we don't leak.

`winedit_set_target` is updated so the inspector immediately points at
the new slot — handy for the user to confirm what just got created.

## Verification

In QEMU, this exact sequence:

1. **`/tmp/launcher_initial.png`** — clean boot, 10 wins, taskbar 0..9.
2. **Close calc** — Ctrl-D, `]`, `c` — `/tmp/launcher_after_close.png`:
   - Calc rectangle gone
   - MON `wins:9`
   - Taskbar 0,2..8 (no 1)
3. **Launcher: spawn calc** — Ctrl-L, `6`:
   - UART log: `[launcher] new app_type=6 at desktop_slot=1 wm_slot=1`
   - **slot 1 reused** ← the entire reason for this iteration
   - `/tmp/launcher_new_calc.png`: new CALC rendered at (200,100,240,160),
     MON `wins:10`, INSPECT `slot 1, app term, x 200 y 100 w 240 h 160`
   - (App label still says "term" because winedit's `app_label`
     function only maps 0..3 to names — see Known issue below.)
4. **Close, then launch a different app on the same slot** —
   Ctrl-D, `c`, Ctrl-L, `3`:
   - UART log: `[launcher] new app_type=3 at desktop_slot=1 wm_slot=1`
   - `/tmp/launcher_help.png`: help text rendered in the new window,
     INSPECT now correctly says `app help`

The slot table is genuinely a slab the user can recycle: any slot, any
app, repeatedly.

## Known issue: app_label

Winedit's `app_label` internal function only maps app_types 0..3 to
strings ("term", "mon", "ide", "help"). For 4..10 it falls through to
the default and returns the "term" string. So calc/clock/bg/etc.
inspect as "term" in the INSPECT panel.

This is a **pre-existing winedit display bug** (it was already wrong
before this iteration — see the journal for `decross`), not something
introduced by the launcher. Cheap fix: extend `app_label` with the
remaining cases. Not done this turn — the launcher is the focus.

## What this enables

The original goal was "only need the windows needed open at any one
time." With these three iterations stacked:

1. **decross** — modules don't depend on each other's state; any can
   be skipped without breaking the world
2. **real-close** — closing fully frees both desktop and wm slots
3. **launcher** — the user can put any app onto any free slot

…you can now boot, close everything you don't want, then launch only
what you do want. Or close→launch a different app to repurpose a
slot. Slot 1 is just memory; what's at slot 1 is up to whoever
registered there last.

## Files in this tarball

- `kernel_main.c` — launcher_pending state + Ctrl-L handler + digit
  dispatch + banner update
- 4 verification PNGs (`launcher_initial`, `launcher_after_close`,
  `launcher_new_calc`, `launcher_help`)
- `*.before-launcher` backup file for kernel_main.c

## Pickup next session

- **Fix winedit `app_label`** for app_types 4..10. Trivial: add four
  more label strings + four more `eq` cases.
- **Winedit skip-alloc=0 in `[`/`]` navigation** — still pending from
  real-close iteration. Now more relevant because the user can have
  free slots interspersed with live ones.
- **shell_repl → text decoupling** — the only remaining cross-shell
  call from the decross audit.
- **Help in focus rotation** — so `help_handle_key` actually receives
  arrow keys.
- **Singleton-vs-instance question** — the launcher creates a new
  desktop slot pointing at the existing app module. So "two calc
  windows" both render the same calc state. To get true instances,
  apps would need per-slot memory, which is a much bigger redesign.
  For now the launcher is a "make sure window for app X exists" tool,
  not "spawn a fresh instance."
- EMMC validation, host_persist BLOCK backend, WM z-order — unchanged
  from previous lists.
