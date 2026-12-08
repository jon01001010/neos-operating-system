# NEos session — NB validator warns on unknown opcodes

Picks up from `SESSION_JOURNAL_polish.md`. The polish iteration ended
with a discovery: NB's bytecode emitter silently drops any unknown
opcode (the "permissive skip" path), and the validator never flags
this. That's how `band` had been silently miscompiling
`shell_taskbar.c` for several iterations before being noticed. This
fixes the foot-gun.

Tarball: **`neos-bm-pi3b-nbwarn.tar.gz`**.

## What ships

A 10-line addition to `src/nb_emit_bytecode.c`. In the permissive-
skip branch (when `strict=0`, which is what the entire shell stack
uses), instead of silently dropping the unknown opcode, print a
warning to stderr that includes:

- the bad mnemonic
- the module name (via `nb_module_filename`)
- the function name
- the line number (from `nb_insn->line`)

Format:

```
nb: WARNING: unknown opcode 'bxor' in monitor::mon_init line=27 — silently dropped (typo? the bytecode WILL be wrong)
```

Behavior is otherwise unchanged — the module still loads, the
unknown opcode is still skipped, the bytecode is still wrong. But
now it's visible. Any future `band`/`bxor`/etc. typo gets surfaced
on the first boot rather than hiding for months.

## Why not just go strict?

The whole shell stack passes `strict=0` to `nb_emit_bytecode`
(`shell_host.c:497`). Switching that to 1 would be a "fail-fast"
fix: any unknown opcode kills the load. Considered, rejected for
this iteration because:

- Some apps may have non-fatal typos that have been working "by
  accident" — we don't know yet without surveying. Strict mode could
  break things that currently boot.
- The warning gives us visibility while leaving the existing escape
  hatch in place. Switching to strict is a separate cleanup — only
  worth doing once the warning's been observed across enough boots.

This is the soft-then-hard pattern: warn first, fail-fast later.

## Verification

Two passes:

### Pass 1 — Codebase clean
Boot with current source. Boot log contains `>>FRAME_READY<<` and
**zero** `nb: WARNING:` lines. This confirms the polish iteration
fixed every existing `band` and there are no other lurking unknown
opcodes.

Snap: `nbwarn_clean.png` — same desktop as before.

### Pass 2 — Warning catches a deliberate typo
Edited `src/shell_monitor.c` to inject `"  bxor\n"` at the top of
`mon_init` (line 37). `bxor` is not a real NB opcode — the real
bitwise XOR is `xor`.

Build clean, boot. The log line:

```
nb: WARNING: unknown opcode 'bxor' in monitor::mon_init line=27 — silently dropped (typo? the bytecode WILL be wrong)
  load monitor   ... ok
```

Confirmed: warning fires precisely when expected, with all the
right metadata. Module continues to load.

The deliberate typo was reverted before shipping. Evidence saved
in `nbwarn_demo.txt` in this tarball.

## Why the line number?

For `bxor` injected at C source line:
```
36: "export func mon_init\n"
37: "  bxor\n"   /* DELIBERATE: ... */
```

The warning printed `line=27` — that's the NB line within the
embedded source string, not the C source line. NB's parser counts
lines in the source it was given (the multi-line concatenated
string literal). It's still useful because each `\n` in the C
literal is one NB line; counting from the start of the const char
array, line 27 is `bxor`.

Future improvement: NB parser could optionally accept a line-offset
hint so warnings include the C source line. Out of scope here.

## Files in this tarball

- `src/nb_emit_bytecode.c` — added the warning fprintf in the
  permissive-skip branch
- `*.before-nbwarn` backup
- 1 verification PNG (nbwarn_clean.png — clean boot, no warnings)
- 1 evidence file (nbwarn_demo.txt — captures the warning text from
  the deliberate-typo test)

## Pickup next session

- ~~**NB validator should warn on unknown opcodes**~~ ✓ Done.
- **Switch shell stack to `strict=1`** — once we've observed enough
  boots without any other lurking warnings, flip the switch and
  make unknown opcodes a hard load failure.
- **shell_repl → text decoupling** — last cross-shell call from the
  decross audit.
- **Help in focus rotation** — so `help_handle_key` actually receives
  arrow keys.
- **Ctrl-F drift** — focus shortcuts use boot-time wm slot indices.
- **Per-instance app state** — biggest open item.
- EMMC validation, host_persist BLOCK backend — hardware pending.
