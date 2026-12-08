# NEos session — IDE Ctrl-T: per-line evaluator

Picks up from `SESSION_JOURNAL_modwire.md`. The user asked: "does
the IDE have an import of the functions?" Honest answer was no —
the IDE is a text editor, not a code-runner. The REPL is the
existing eval surface. They picked "Wire host_call_by_name into
IDE + run command."

This iteration adds Ctrl-T: type `<mod> <fn> [args]` on any line in
the IDE, press Ctrl-T, the kernel calls that function and appends
the result on the next line. Turns the IDE into an interactive
evaluator.

Tarball: **`neos-bm-pi3b-iderun.tar.gz`**.

## What ships

A new keystroke handler in `kernel_main.c` for `0x14` (Ctrl-T):

1. Read the cursor's line from the IDE via `ide_cursor_line` and
   `ide_char_at(line, col)` — char-by-char until `b == 0` (out of
   range / end of line).
2. Parse on whitespace: `tokens[0]` = module, `tokens[1]` = function,
   `tokens[2..]` = up to 4 decimal i32 args (supports leading `-`).
3. Dispatch via `callN(sh, mod, fn, n_args, ...)`.
4. Format `= <result>` (or `[err rc=<code>]`) and inject below the
   command via `ide_newline` + `ide_insert_char` per byte.

Existing IDE shortcuts unchanged:
- **Ctrl-G**: still compiles+loads the entire IDE buffer as an NB
  module (the powerful path — full programs)
- **Ctrl-K**: clear buffer
- **Ctrl-T**: NEW — single-line evaluator (the lightweight path)

The dual binding makes the IDE comfortable for both quick
exploration (Ctrl-T per line) and longer programs (Ctrl-G).

## Why this is small

I expected to add an import to the IDE's NB source. Turned out
unnecessary — the IDE doesn't need to know about
`host_call_by_name` at all. The kernel already has direct access
to dispatch any module's function via `callN`. The only IDE
exports needed were the read accessors (`ide_char_at`,
`ide_cursor_line`) which were already there.

So: ~80 lines of C in kernel_main.c, zero changes to the IDE
module, zero changes to host_persist or any other shell.

## Verification (in QEMU)

Boot, focus IDE (Ctrl-N), type `cron cron_count`, press Ctrl-T:

- IDE buffer:
  ```
  cron cron_count
  = 1
  ```
- UART log: `[ide-run] cron cron_count -> = 1`

Three calls verified end-to-end (visible in `iderun_*.png` and the
UART log):

```
[ide-run] cron cron_count -> = 1                  (one heartbeat job)
[ide-run] canary cn_count -> = 1                  (one canary placed)
[ide-run] checksum crc32 -> = 249117648           (CRC32 of 64 zeros)
```

Error path:

```
[ide-run] bogus thing -> [err rc=-2]              (module not found)
```

Each appended into the IDE buffer as a new line below the command
(visible in `iderun_canary2.png`).

## What this gets you

- Quick interactive checks: "is cron alive?" `cron cron_count` Ctrl-T.
- Verify hand-built data: `checksum crc32 0 64` Ctrl-T.
- Confidence-build: `canary cn_check_all` Ctrl-T → `= 0` means heap
  intact.
- Light scripting: type a series of commands, run them line by line.

The REPL still exists and works the same; the IDE Ctrl-T is the
in-editor convenience.

## Limits

- 4 numeric args max per call (extending requires updating the
  parser; covers most current functions)
- No string args (strings live in module memory; can't be passed
  inline as text)
- No floating-point parsing (would need `f32`-aware parsing)
- Output is appended into the same buffer — long sessions need
  Ctrl-K to reset

These are easy follow-ups; not blocking.

## Files in this tarball

- `kernel_main.c` — Ctrl-T handler (~80 LOC) + banner update
- `*.before-iderun` backup
- 4 verification PNGs (iderun_*.png)

## Pickup list

- ~~**Wire IDE to call functions**~~ ✓ Done.
- **String-arg support** in Ctrl-T parser — would enable e.g.
  `host_persist host_persist_save mykey myvalue`
- **`shell_get_program` API** — still needed for several future
  things (registry name display, NB-side checksum across modules)
- **EMMC validation on real Pi 3B** — hardware
- **Wraparound + compaction** for persist BLOCK — when log fills
- **Phase 2 registry** — generic kind=APP/KEY/THEME
- **Help text expansion** — cosmetic
- Per-instance arc — paused for browser
