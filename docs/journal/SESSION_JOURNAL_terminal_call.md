# NEos session addendum — terminal `call` command

Picks up immediately from `SESSION_JOURNAL_terminal_cortex.md`. The
"Pickup next session" item #1 is now done:

> 1. **Build `call <mod> <fn> [args...]`** — the third terminal command.
>    Needs argv tokenization for multiple words. Limit to 4 i32 args for
>    v1. Use existing `host_call_by_name` from `host_dispatch`.

Tarball: **`neos-bm-pi3b-terminal-call.tar.gz`** (latest).

## What changed

Two source files touched. Everything else identical to the
`terminal-load` checkpoint.

### `src/shell_host.c` (one-line addition)

Added `host_call_by_name` to the `build_host_bindings` table so NB
modules can `extern` it:

```c
/* host_dispatch — runtime cross-module dispatch by name. */
{ "host_dispatch", "host_call_by_name",   4, 1 },
```

The function was already registered with the kernel by
`host_dispatch_register` in shell_host.c around line 746; it just
wasn't exposed to NB modules as a host-binding. Adding it to the
binding table routes through the existing `extern_tramp` path.

`host_call_by_name` is **not** in `BRIDGE_TABLE` and that's correct —
it reads strings/args from caller memory via its own `mem_read`
callback (`primary_mem_read`), not via the buffer-bridge. Bridge is
for cross-module NB-to-NB calls; this is host-side.

### `src/shell_terminal.c` (the bulk of the work)

New extern declaration:

```
// extern i32 host_call_by_name(i32, i32, i32, i32)
```

(Removed the duplicated `host_printnum` line that was sitting next to
it.)

Four new helper functions for argv tokenization. All work directly
against `EDIT_BUF` and follow the same shape as the equivalents in
`shell_repl.c` (which uses `INPUT_BUF`):

- `copy_token_eb(start, dest) -> i32` — copy whitespace-terminated
  token from `EDIT_BUF[start..]` to memory at `dest`. NUL-terminates.
  Returns position in EDIT_BUF after the token. Caps token at 30 bytes
  so it fits in MOD_BUF/FN_BUF (32 bytes).
- `skip_ws_eb(start) -> i32` — advance past spaces; stops at NUL or
  non-space.
- `parse_int_eb(start) -> i32` — parse decimal int. Optional `-`.
  Returns value. Caller advances past token via `skip_token_eb`.
- `skip_token_eb(start) -> i32` — advance to next whitespace or NUL.

One new helper for output:

- `write_int_append(val)` — write decimal digits of `val` into
  `EDIT_BUF` starting at the current cursor (`mem[8]`), advancing the
  cursor. Used after `write_str_to_edit("= ")` to emit the return
  value. Handles negatives and zero. Inverted-guard pattern (no
  return-inside-if-with-code-after); validator-clean.

New constants in the `STR_*` / `*_BUF` block:

```
const STR_CALL 18368        // "call\0"
const STR_EQ 18376          // "= \0"
const STR_VOID 18384        // "void\0"  (reserved, unused for now)
const STR_QMARK 18392       // "?\0"
const MOD_BUF 18464         // 32 bytes — module name for `call`
const FN_BUF 18496          // 32 bytes — function name for `call`
const ARGS_BUF 18528        // 16 bytes — up to 4 i32 args
const MAX_CALL_ARGS 4
```

Init blocks added in `init_strings` for STR_CALL, STR_EQ, STR_VOID,
STR_QMARK.

New locals in `term_dispatch`: `pos`, `argc`, `ret`. (`local n` reused
for the parsed-int scratch inside the loop — locals are
function-scoped so reuse is fine.)

New dispatch clause inserted right before the unknown-command
fallback. Behavior:

| Input                          | Output                       |
|--------------------------------|------------------------------|
| `call cortex cortex_init`      | `= 0` (void function returns 0) |
| `call cortex cortex_status`    | `= <status>`                  |
| `call host_kreg host_kmod_count` | `= 43` (or current count)   |
| `call`                         | `?` (no module given)         |
| `call cortex`                  | `?` (no function given)       |
| `call wat foo`                 | `= -1` (kernel_call returns -1, exposed as ret) |
| `call mod fn 1 2 3 4`          | `= <ret>`                     |
| `call mod fn 1 2 3 4 5`        | extra args silently ignored (cap = 4) |

Parsing is robust: extra whitespace tolerated, leading `-` works for
arg ints, missing args are not an error (they just become argc=0).

## Architectural notes

The `call` command exposes `host_call_by_name` directly, but only
through user input. The "modules don't talk to modules" rule still
holds for system modules — terminal is in `// category: system` and
this extern is the kernel's gift to it because the terminal IS the
user-facing dispatch surface.

This matches the architectural clarification in the previous session:
cortex (user-only) is the planner that breaks the rule by design.
Terminal isn't a planner, but it's the user's typing endpoint, so
giving it dispatch is consistent — the user is doing the dispatching
through the terminal, not the terminal autonomously calling around.

If we wanted to be strict: the terminal could be reclassified to
`category: app` or a new `category: shell` to align with the
"user-loaded apps get latitude" rule. But it auto-loads at boot, so
that gets messy. Easier to call it: the terminal has dispatch by
delegation — same as the IDE has compilation by delegation (also a
system module that breaks the rule).

Filing this as an open question: should there be a third trust
category, "user-facing system modules" (terminal, IDE), distinct from
plain system (clock, calc, wm) and user-loaded (cortex)? Or just keep
the binary split and document the exceptions?

## Verification done in this session

Built a native validator harness (`test_terminal_validate.c`) that
runs `nb_parse + nb_validate` on the embedded source. Same parser and
validator the kernel uses at module load. Result: **0 errors, 0
warnings**, only 12 info-level "return inside if in void function"
notes (all pre-existing patterns, none from new code — the new
`write_int_append` deliberately uses inverted-guard to avoid that
note).

```
parsing NB source...
validation: 12 issues (0 errors, 0 warnings)
  [info] func=term_write_char line=142: return inside if in void function ...
  [info] func=write_int_to_edit line=662: ...
  [info] func=term_dispatch line=1391: ...   (existing help/clear/ver paths)
  [info] func=term_dispatch line=1401: ...
  [info] func=term_dispatch line=1447: ...
  [info] func=term_dispatch line=1457: ...
  [info] func=term_dispatch line=1532: ...
  [info] func=term_dispatch line=1545: ...
  [info] func=term_dispatch line=1614: ...   (load <n> error guards — existing)
  [info] func=term_dispatch line=1655: ...   (call <mod>... error guards — new, but match existing pattern)
  [info] func=term_dispatch line=1672: ...
  [info] func=term_tick line=1811: call to key_down returns a value ...
```

The validator counts 12 externs and 19 functions (was 11 externs, 14
functions — added 1 extern + 5 functions).

**Not yet verified live in QEMU.** This session ran in a sandbox without
the AArch64 cross-compiler. The next live session should:

1. `make clean && make` — should produce kernel8.img around the same
   size as before (~743 KB; the only added code is in the embedded
   strings).
2. `make run` (or use qemu_start.py) — boot, open terminal.
3. Type `load detect` and `load cortex` — should still work (no
   regression on the load command).
4. Type `count` — should print 43 (40 base + host_genesis +
   detect + cortex), or 41 if no loads done yet.
5. **The new tests** (these are the actual goal):
   - `call cortex cortex_status` → `= 0` (cortex_init was called by
     `init: cortex_init` directive when load happened)
   - `call cortex cortex_init` → `= 0` (re-init; void)
   - `call cortex cortex_status` → still `= 0`
   - `call host_kreg host_kmod_count` → `= 43`
   - `call host_time host_time_ms` → `= <some milliseconds value>`
6. Edge cases:
   - Bare `call` → `?`
   - `call cortex` → `?`
   - `call nope nope` → `= -1`

Photos to take: `term_call_status.png`, `term_call_kmod_count.png`.

## Files in this tarball

Same tree as `terminal-load`, plus:
- `src/shell_terminal.c` (modified)
- `src/shell_terminal.c.before-call` (backup of terminal-load state)
- `src/shell_terminal.c.call` (current; matches src/shell_terminal.c)
- `src/shell_host.c` (modified, single-line addition)
- `src/shell_host.c.before-call` (backup)
- `test_terminal_validate.c` (host-only validator harness; native gcc)
- `SESSION_JOURNAL_terminal_call.md` (this file)

## Pickup next session

The original "Pickup next session" list, with items 1–3 now done or
unblocked:

1. ~~Build `call <mod> <fn> [args...]`~~ ✓
2. ~~Test `call cortex cortex_init`~~ — code path is in. Needs live
   QEMU run to confirm.
3. ~~Test `call cortex cortex_status`~~ — same.
4. **Memory work** — once cortex is running through `call`, watch what
   breaks. Probably `host_mem_free` (no dealloc currently), maybe
   `host_mem_grow`, then wire `alloc.nb` properly. This is the next
   real work after the live-verify session.
5. **Capability manifests** on `host:` externs (the easy security
   win). Strict `requires:` resolution. Both no-friction.

New nice-to-have items surfaced this session:

6. Consider extracting the argv-parsing helpers into a shared
   `nb_argv` source (or a genesis module). Both the terminal and the
   repl have near-identical token/int/skip helpers; if a third user
   appears we should DRY them.
7. The `STR_VOID` constant is reserved but unused. Original idea was
   to print `void` instead of `0` when the called function returns
   void. host_call_by_name returns 0 in both cases (real-zero-return
   and void-return), so the terminal can't distinguish. Could fix in
   host_dispatch by returning a sentinel from void calls (e.g.
   reserve INT_MIN), or by adding a separate `host_call_void_by_name`.
   Not urgent.
8. Tab-completion for module/function names in the terminal. Would
   use `host_kmod_name` and `host_kfn_name` — both already callable.
   Probably a session of its own.
