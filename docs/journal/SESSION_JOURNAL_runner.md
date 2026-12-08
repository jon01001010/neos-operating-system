# NEos session — runner module: Ctrl-T behavior leaves the kernel

Picks up from `SESSION_JOURNAL_iderun.md`. The previous iteration
shipped Ctrl-T as 80 lines of C in `kernel_main.c`. The user's note:
"the cntrl - t just gets called" — meaning the kernel should just
say "fire Ctrl-T," not implement what Ctrl-T does. Behavior belongs
in a module.

Tarball: **`neos-bm-pi3b-runner.tar.gz`**.

## What ships

A new NB module **`runner`** that owns command-line parsing,
dispatch, and result formatting. The kernel's Ctrl-T handler shrinks
to a single line:

```c
if (ch == 0x14) {
    callN(sh, "runner", "run_focused_line", 0, 0,0,0,0, NULL);
    continue;
}
```

The runner module:

- Imports `host_call_by_name`, `ide_cursor_line`, `ide_char_at`,
  `ide_newline`, `ide_insert_char`
- Exports `run_init`, `run_focused_line`
- Reads the cursor's IDE line one byte at a time via the IDE's
  exported accessors (no cross-module memory hack needed — function
  calls already work across modules)
- Parses module name + function name + up to 16 decimal i32 args
- Calls `host_call_by_name(MOD_NAME, FN_NAME, ARGS_BUF, argc)`
- Formats the result via its own internal `itoa` and writes back
  to the IDE through `ide_newline` + `ide_insert_char`

About 240 lines of NB. The kernel's role is: dispatch the
keystroke. That's it.

## The architectural shift

Before:
```
kernel_main.c
  └── 80 LOC of parse/call/format inline
```

After:
```
kernel_main.c
  └── callN(sh, "runner", "run_focused_line", ...)
      ↓
runner module
  ├── reads IDE buffer (via ide_char_at)
  ├── parses tokens
  ├── dispatches via host_call_by_name
  └── writes result back (via ide_insert_char + ide_newline)
```

The kernel is the *router*. The runner is the *interpreter*. The
IDE is the *editor*. No piece does anyone else's job.

## Why this matters beyond Ctrl-T

The pattern generalizes:

- **Ctrl-G** (compile-and-load buffer) — currently 80 LOC in kernel,
  could be a module with a `compile_focused_buffer` export
- **Launcher** (Ctrl-L + digit) — currently kernel C, could be a
  module
- **Close-all-but-IDE** (Ctrl-X) — currently kernel C, could be a
  module that owns "session housekeeping"

Each of these is "kernel reads a key → kernel does something
specific to that key." The "something specific" is policy, not
mechanism. Policy belongs in modules.

This iteration proves it works for one key. The remaining ones
follow the same template.

## Cross-module mechanics — what made this clean

A tempting design would have been: `runner` exposes
`run_line(buffer_ptr, len)` and the kernel passes the IDE's buffer
pointer. That doesn't work because each module has its own memory
page; pointers don't translate.

Instead, runner walks the IDE byte-by-byte by calling
`ide_char_at(line, col)`. Cross-module *function calls* already
work via `extern_tramp`. No new bridge machinery needed.

This is a useful pattern: when one module needs another's data,
have the source module expose accessors and let the consumer call
them. Treat memory as the source's private space.

## Verification (in QEMU)

Boot, focus IDE (Ctrl-N), type, press Ctrl-T:

```
cron cron_count
= 1
checksum crc32 0 64
= 249117648
```

Same observable behavior as the previous iteration (`iderun`), now
produced by the runner module instead of kernel C. Module count
visible in NEos panel: `mods:29` (was 28; +1 for runner).

Boot log: `load runner ... ok`. Zero traps.

## Files in this tarball

- `src/shell_runner.c` — new module (~240 lines NB + C wrapper)
- `src/shell_runner.h` — header
- `kernel_main.c` — apps[] entry, run_init call, Ctrl-T shrunk to 4
  lines (was ~80)
- `Makefile` — added shell_runner.c
- `*.before-runner` backups
- 2 verification PNGs (runner_test2.png, runner_test4.png)

## Architecture pickup list

- ~~**Ctrl-T behavior in a module**~~ ✓ Done (runner).
- **Ctrl-G in a module** — same pattern. Probably `compiler` module
  that wraps shell_load_nb_source flows.
- **Launcher in a module** — Ctrl-L + digit dispatch, app spawning,
  geometry from registry. Could be `launcher` module.
- **fnreg** — function-registry module so Ctrl-T can validate
  before calling, autocomplete, list available functions.
- **keymap** — when we have several handlers in modules, the
  keymap lookup pattern (data-driven keystroke routing) becomes
  the cleanest dispatcher.

## Other pickup list

- **EMMC validation on real Pi 3B** — hardware
- **Wraparound + compaction** for persist BLOCK
- **Phase 2 registry** — generic kind=APP/KEY/THEME
- **Help text expansion** — cosmetic
- Per-instance arc — paused for browser
