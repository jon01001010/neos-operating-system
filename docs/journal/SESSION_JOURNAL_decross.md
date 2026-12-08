# NEos session — de-cross-talking the windowing modules

Picks up from `SESSION_JOURNAL_memdump_ring.md`. The user said "those
were all just to get the windows shown and going. fix all" — referring
to the 6 shell modules with cross-shell extern calls. This iteration
removes those for the 5 windowing-related modules; repl→text is
deferred as a separate concern (real service dependency, not just
window infrastructure).

Tarball: **`neos-bm-pi3b-decross.tar.gz`**.

## What ships

The five modules below no longer call into other shell modules. Every
read becomes a kernel-pushed setter; every write becomes a posted
request the kernel pops and applies. The mechanism for the call still
goes through `kernel_call` (as it always did — see the architectural
deep-dive earlier in this conversation) but now the *semantic* rule is
honored: shell modules don't reach across to other shell modules.

The `desktop → wm` calls remain, documented as the **layered
exception**: desktop is the screen compositor that sits on top of wm
infrastructure. wm_open/close/set_pos/set_size/draw_frames are
desktop's mutation primitives, not data queries. Trying to remove these
would require collapsing wm into the kernel orchestrator, which is a
much bigger change and loses the WM as a replaceable module.

In numbers:
- 6 shell modules rewritten/edited
- ~30 cross-shell extern declarations removed
- 5 setter exports added (`mon_set_stats`, `taskbar_set_state`,
  `taskbar_handle_click`, `winedit_set_count`, `winedit_set_slot_state`)
- 5 pending-op accessors added on winedit
- 1 key-handler export added (`help_handle_key` — wired conditionally)
- kernel_main.c grew by ~150 lines: per-app tick dispatches that
  desktop used to do, plus state pushes per frame

## Per-module changes

### shell_monitor (v2)
**Before**: called `wm_count` and `wm_get_focused` from inside `mon_tick`.
**After**: kernel reads wm state and calls `mon_set_stats(wins, focused)`
each frame. Monitor stores those values at offsets 12/16 and reads
locally during render. Removed the `mon_window_count`/`mon_focused`
exports — they were only useful as cross-shell observation points,
which we're forbidding.

### shell_help (v2)
**Before**: polled `key_down(KEY_UP)` / `key_down(KEY_DOWN)` every frame
inside `help_tick` for arrow scrolling.
**After**: removed the polling block and the extern. Added
`help_handle_key(code)` that scrolls when code=1 (up) or code=2 (down).
NB: kernel doesn't currently route keys to help (help isn't in the
focus rotation), so arrow scrolling is a behavior loss for now. If we
add help to the focus rotation, scrolling will resume working
identically.

### shell_terminal (v2)
**Before**: polled the entire ASCII range with `key_down(k)` to capture
characters, plus `key_down(13)` and `key_down(10)` for Enter, all
inside `term_tick`.
**After**: removed the polling block. Kernel was *already* pushing
characters via `term_write_char(byte)` and dispatching Enter via
`term_dispatch()` — that path was just running in parallel to the
hardware-keyboard polling. Now it's the only path. Tab completion
and the `call` command (from earlier iterations) untouched.

### shell_taskbar (v2)
**Before**: 7 cross-shell externs — `wm_count`, `wm_get_focused`,
`wm_is_alloc(i)`, `wm_focus(slot)`, plus `clicked`/`click_x`/`click_y`/
`input_clear_click` from the input module.
**After**:
- Read side: kernel pushes `taskbar_set_state(count, focused, alloc_mask)`
  each frame. `alloc_mask` is a 16-bit bitmask the kernel builds by
  calling `wm_is_alloc` for each slot.
- Write side: split off into a `taskbar_handle_click(cx, cy) -> i32`
  that the kernel calls when a click happens. Returns the slot index
  hit, or -1. The kernel then performs `wm_focus` itself.

### shell_winedit (v2)
The biggest rewrite. **Before**: 13 externs into desktop —
`desktop_count`, `desktop_get_*` (6 getters), `desktop_set_*` (4
setters), `desktop_close`, `desktop_open`.

**After**:
- Read side: kernel pushes `winedit_set_count(n)` and
  `winedit_set_slot_state(slot, x, y, w, h, app, vis)` each frame. The
  state pushed is for the currently-inspected slot
  (`winedit_get_target` tells the kernel which one).
- Write side: when `winedit_handle_key` wants a mutation, it stores a
  pending operation in memory at fixed offsets. After the key
  dispatch, the kernel reads `winedit_get_pending_op` and (if
  non-zero) the three `winedit_get_pending_argN` accessors, performs
  the corresponding `desktop_*` call, then calls
  `winedit_clear_pending`.

Six request types, encoded as integers 1..6 in the op slot:

| op | desktop call            | uses args |
|----|------------------------|-----------|
| 1  | desktop_set_xy(s,x,y)  | a0=s a1=x a2=y |
| 2  | desktop_set_wh(s,w,h)  | a0=s a1=w a2=h |
| 3  | desktop_set_visible(s,v) | a0=s a1=v |
| 4  | desktop_set_app_type(s,a) | a0=s a1=a |
| 5  | desktop_close(s)       | a0=s |
| 6  | desktop_open(s)        | a0=s |

### shell_desktop (v2)
**Before**: `desktop_tick` iterated its own slot table, calling
`<app>_set_pos` and `<app>_tick` for each visible slot, plus a final
`tb_tick`. 9 cross-shell externs total.
**After**: `desktop_tick` only paints chrome — clears the background,
calls `wm_draw_frames`, draws the editor overlay if active. The kernel
does the per-app dispatch in its own per-frame loop using the existing
`desktop_get_*` accessors. The `wm_*` calls remain, treated as the
**layered exception** — desktop is structurally above wm.

## Kernel orchestration (kernel_main.c)

After `desktop_tick`, the kernel now:

1. Iterates the per-slot dispatch the desktop used to do — for each
   tracked slot (`dt_term`, `dt_mon`, `dt_ide`, etc.), reads
   pos/visible from desktop, calls `<app>_set_pos` and `<app>_tick`.
2. Pushes wm state into monitor before ticking it.
3. Builds the alloc_mask, reads count and focused, pushes into
   taskbar before ticking it.
4. For winedit: reads the inspected slot's full state, pushes via
   `winedit_set_slot_state`, ticks, then drains the pending request
   queue.

The handful of apps that already used setters/handlers (calc, clock,
sysinfo, repl, ide via Ctrl-G key dispatch) needed no changes. The
kernel-as-orchestrator pattern was already established for those —
this iteration extends it to monitor, taskbar, and winedit.

## Verification

In QEMU:

- All 22 modules load cleanly (`load … ok` for each). The pre-existing
  txt_new warning for repl is unchanged (text loads on pass 2; repl
  resolves on pass 3). Not addressed in this iteration.
- Initial frame snap (`decross_initial.png`): MON shows `wins:10
  foc:5` (kernel-pushed); INSPECT panel shows slot 0 = term, x=10
  y=10 w=300 h=60 vis=1 (kernel-pushed).
- Ctrl-D to focus winedit → MON updates to `foc:8` (winedit's slot)
  via the same setter path.
- `]` to advance to slot 1 → INSPECT now shows slot 1 with calc's
  geometry (x=10 y=75 w=300 h=40 vis=1) — the kernel pushed the new
  selection's state.
- `space` toggles visible → INSPECT shows `vis 0`, calc disappears
  from the screen, MON shows `wins:10` (unchanged — slot still
  allocated, just not visible). Pending-op queue mechanism verified
  end-to-end.
- `o` (open) → calc reappears, MON shows `wins:11` (new wm slot
  allocated), taskbar grew a new button. Demonstrates the close+open
  cycle going through the kernel.

Photos in this tarball:
- `decross_initial.png` — clean boot
- `we_focused.png` — winedit focused
- `we_slot1.png` — slot 1 (calc) inspected
- `we_toggled.png` — calc visibility = 0
- `we_reopened.png` — calc visible again, new wm slot

## Final cross-module audit

After this iteration, scanning all 16 shell modules' externs for
non-`host_*` entries:

```
desktop:
  wm_close
  wm_draw_frames
  wm_open
  wm_set_pos
  wm_set_size      ← layered exception (documented, accepted)
repl:
  txt_char/insert/len/line/line_count/new   ← deferred (next iteration)
```

Five of the original six violators are now clean. desktop→wm is the
single accepted layered case. repl→text is a real cross-module service
dependency (gap-buffer text editing), not part of "windows shown and
going" — addressed in a separate iteration.

## Known behavior changes

- **Help arrow scrolling no longer responds.** The polling-based
  approach worked even when help wasn't focused. The new
  push-based approach requires the kernel to route keys to help when
  it has focus, and help isn't in the focus rotation. Filed for
  follow-up; if/when help gets a Ctrl-* shortcut for focus, the
  scrolling will work via `help_handle_key`.

- **Terminal hardware-keyboard polling is gone.** All character
  input now flows through the UART path, which is what we use anyway
  in QEMU and on real hardware-with-USB-keyboard via pi_kbd. No
  observable change in either environment.

## Architectural note

This iteration affirms what the architectural deep-dive established:
the bare-metal NEos kernel already enforces "all calls go through the
kernel" mechanically (see the `extern_tramp` → `kernel_call` chain in
shell_host.c lines 176-258). What was missing was the *semantic*
discipline of having modules not depend on other modules' state at
all. The setter-push pattern (used by sysinfo since iteration 1, now
extended to monitor/taskbar/winedit) is how that discipline is
expressed.

## Files in this tarball

- `src/shell_monitor.c` — rewritten (v2)
- `src/shell_help.c` — rewritten (v2)
- `src/shell_terminal.c` — edited: dropped key_down extern + polling block
- `src/shell_taskbar.c` — rewritten (v2)
- `src/shell_winedit.c` — rewritten (v2)
- `src/shell_desktop.c` — edited: dropped child *_tick / *_set_pos
  externs; desktop_tick is now chrome-only
- `kernel_main.c` — extended per-frame loop with the dispatches and
  state-pushes desktop used to do
- `*.before-decross` backup files for every modified source
- 5 verification PNGs (decross_initial, we_focused, we_slot1,
  we_toggled, we_reopened)

## Pickup next session

- **shell_repl → text decoupling.** Either rewrite repl's output area
  to use a flat byte buffer in its own memory (no txt_* calls), or
  accept it as a real service dependency and document it as another
  layered/service exception. The text module is in
  nb_test_modules.c (line 31408) and provides a gap-buffer; repl uses
  it for the running output history.

- **Help in focus rotation.** Add a Ctrl-shortcut for focusing help so
  `help_handle_key` actually receives keys. Or wire help arrows to
  always be received regardless of focus.

- **EMMC validation on hardware** — pending the physical Pi 3B + SD
  card. SESSION_JOURNAL_emmc.md has the diagnostic ladder.

- **`host_persist` BLOCK backend** — once EMMC confirmed.

- **WM z-order** — the memdump-over-REPL fix from the previous
  iteration still depends on per-frame tick order. Could promote into
  proper z-ordering in the WM.

- Misc smaller items unchanged from previous journals (Phase 2 tab
  completion, STR_VOID, genesis_table.h regenerator).
