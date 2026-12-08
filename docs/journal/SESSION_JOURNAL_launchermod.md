# NEos session — launcher module: app-spawning leaves the kernel

Picks up from `SESSION_JOURNAL_runner.md`. Same pattern, applied to
the launcher: app-spawning policy moves out of `kernel_main.c` into
its own NB module. The kernel keeps shrinking.

Tarball: **`neos-bm-pi3b-launchermod.tar.gz`**.

## What ships

A new NB module **`launcher`**. Owns the entire Ctrl-L digit flow:

- Print the menu prompt (host_print_str)
- digit → app_type with the 9→10 repl remap
- Single-instance enforcement (iterate desktop, skip unallocated,
  match app_type; if found, focus and return)
- Default geometry from registry with sensible fallback
- wm_open → desktop_register → wm_focus → winedit_set_target
- Failure cleanup (close wm slot if desktop_register fails)

Exports: `launcher_init`, `launcher_begin`, `launcher_handle_digit`.

The kernel's launcher block shrinks from ~85 lines to ~18:

```c
if (ch == 0x0C) {
    launcher_pending = 1;
    callN(sh, "launcher", "launcher_begin", 0, 0,0,0,0, NULL);
    continue;
}
if (launcher_pending) {
    launcher_pending = 0;
    if (ch >= '0' && ch <= '9') {
        callN(sh, "launcher", "launcher_handle_digit",
              1, ch - '0', 0,0,0, NULL);
    } else {
        printf("[launcher] cancelled\n");
    }
    continue;
}
```

The kernel only does keystroke gating: "after Ctrl-L, the next
keystroke is a digit if it's between '0' and '9'." Everything else
is launcher's job.

## Bugs found and fixed during the move

**1. host_print prints integers, not strings.** First version called
`host_print(MENU_STR)` to print the menu prompt — got `64` printed
to UART (the address). Fixed: use `host_print_str` which reads
NUL-terminated strings from module memory.

**2. find_existing_dt didn't skip freed slots.** The single-instance
check iterated all desktop slots and matched on app_type, but
forgot to filter on `desktop_get_alloc(idx)`. Result: after closing
calc and re-launching, the launcher "found" the freed slot and
tried to focus it (vis=0, slot orphaned in INSPECT panel). Fixed
by adding `desktop_get_alloc` to launcher's imports and skipping
unallocated slots in the iteration.

This bug existed in the C version too — but the C version had a
helper (`find_wm_slot_for_app`) that did check `alloc`. When I
ported the logic, I copied the wrong shape. Reading the original
helper carefully would have caught it. Lesson: when porting, port
the helper, not just the inline logic.

## Verification (in QEMU)

Boot, then:

1. **Close calc** — Ctrl-D ] c → calc closes (taskbar shows slot 1
   absent, wins drops to 9).
2. **Launch via Ctrl-L 6** — calc reappears at registry geometry
   (10, 75, 300, 40), vis=1, focused. wins back to 10.
3. **Try to launch again with Ctrl-L 6** — no duplicate. Still 10
   windows. Single-instance enforcement working.

Boot log: `load launcher ... ok`. No traps. `mods:30` (was 29).

## What this means architecturally

Two of the kernel's hardcoded keystroke handlers now live in
modules: Ctrl-T (runner) and Ctrl-L digit (launcher). Both follow
the same shape:

```
[kernel]               [module]
- read keystroke       - read state from other modules
- gate (yes/no)         (via cross-module function calls)
- callN one entry      - apply policy
                       - effect changes via accessors
```

What's still in kernel C:
- **Ctrl-G** (compile-and-load IDE buffer) — biggest remaining
  hardcoded handler, ~80 LOC. Same template as runner.
- **Ctrl-X** (close-all-but-IDE) — small, ~15 LOC
- **Ctrl-W** (close focused window) — small
- **Tab** (cycle focus) — small
- **Edit-mode arrow keys** (resize/move) — ~40 LOC

Each can move out using the same template. None are blocking the
next iteration.

## Files in this tarball

- `src/shell_launcher.c` — new module (~200 lines NB + C wrapper)
- `src/shell_launcher.h` — header
- `kernel_main.c` — apps[] entry, launcher_init call, kernel
  Ctrl-L+digit handler shrunk from ~85 lines to ~18
- `Makefile` — added shell_launcher.c
- `*.before-launchermod` backups
- 2 verification PNGs (launcher_v2_relaunch.png, launcher_singleton.png)

## Pickup list

- ~~**Launcher in a module**~~ ✓ Done.
- **Ctrl-G in a module** — biggest remaining, gives the kernel the
  same shape as Ctrl-T after this. Probably `compiler` module.
- **Ctrl-X in a module** — small, same template
- **String args in runner** — would unlock half of host functions
- **Better errors + :list command** — fnreg foundation
- **fnreg** — function-registry, the data module for IDE intelligence
- **EMMC validation on real Pi 3B** — hardware
- Per-instance arc — paused for browser
