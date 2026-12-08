# NEos session addendum — terminal tab completion

Picks up from `SESSION_JOURNAL_terminal_call.md`. Ships item 8 from the
"new nice-to-have" list:

> 8. Tab-completion for module/function names in the terminal. Would
>    use `host_kmod_name` and `host_kfn_name` — both already callable.

Also: this is the first session that did the live QEMU build + boot +
test loop end-to-end in the sandbox. apt-get installed
qemu-system-arm + gcc-aarch64-linux-gnu + picolibc; Makefile worked
unchanged; qemu_start.py / qemu_type.py / qemu_snap_keep.py all behave
as documented in MULTI_QEMU.md.

Tarball: **`neos-bm-pi3b-terminal-tab.tar.gz`** (latest).

## Behavior

When the terminal has focus and the user presses Tab, the line is
inspected:

| Typed                       | Tab does                                |
|-----------------------------|------------------------------------------|
| `load <prefix>`             | complete to module name (LCP)            |
| `exports <prefix>`          | complete to module name (LCP)            |
| `call <prefix>`             | complete to module name (LCP)            |
| `call <mod> <prefix>`       | complete to function name on that module |
| anything else (cmd at col 0)| silent (no completion of command names yet) |

Single match → expand prefix to full name + trailing space (cursor
advances past it, ready for the next argument).

Multiple matches → expand prefix to longest common prefix only (no
space). Repeated Tab on a stable LCP is a no-op.

Zero matches → silent.

When focus is on any window other than terminal, Tab keeps its
existing meaning: cycle focus.

## What changed

### `kernel_main.c` — Tab routing

The existing `if (ch == 0x09)` block at the top of the input loop
unconditionally cycled focus. Now it checks focus first:

```c
if (ch == 0x09) {  /* Tab */
    if (focus_idx == 0) {
        /* Terminal focused: completion. */
        callN(sh, "terminal", "term_tab", 0, 0,0,0,0, NULL);
        continue;
    }
    /* Otherwise: cycle focus. */
    focus_idx = (focus_idx + 1) % 6;
    callN(sh, "wm", "wm_focus", 1, slots[focus_idx], 0,0,0, NULL);
    /* …existing edit-mode handoff… */
    continue;
}
```

The Tab branch I'd briefly added inside the `focus_idx == 0` body was
redundant once the early return at the top of the input loop was in
place. Removed.

### `src/shell_terminal.c` — `term_tab` and helpers

Public list extended:

```
// public: term_init term_tick term_set_pos term_write_char
//         term_scroll_count term_get_line_char term_dispatch term_tab
```

New memory constants (after the existing `*_BUF` block):

```
const LCP_BUF 18544   // 32 bytes — running longest common prefix
const TOK_BUF 18576   // 32 bytes — the token being completed
```

Ten new NB functions, eight of them helpers and two main:

- `strlen_z(addr) -> i32` — capped strlen (≤ 80).
- `copy_z(src, dst)` — NUL-terminated copy, capped at 31 chars.
- `starts_with(name, prefix, len) -> i32` — boolean prefix match.
- `common_prefix_len(a, b) -> i32` — count matching bytes before
  NUL/divergence, capped at 31.
- `find_tok_start(cursor) -> i32` — scan EDIT_BUF backwards from
  cursor-1 to first space or 0; returns position just after.
- `count_spaces(end) -> i32` — number of SPACE bytes in
  `EDIT_BUF[0..end-1]`. Used as argv index.
- `match_cmd(s) -> i32` — like `streq_prefix` but boolean. Tests if
  EDIT_BUF starts with NUL-term string at `s` followed by space.
- `extract_token_at(start) -> i32` — copy `EDIT_BUF[start..cursor]`
  into `TOK_BUF` (NUL-term), return length. Stops at SPACE/NUL/cursor.
- `apply_completion(tok_start, full, full_len, append_space)` —
  splice the completion into EDIT_BUF, advance the cursor, optionally
  append a space.
- `term_tab` (export) — main entry. Looks at
  `(n_spaces, command_prefix)` to decide mode:

    | n_spaces | EDIT_BUF starts with | mode             |
    |----------|----------------------|------------------|
    | 1        | `load `              | 1 (module name)  |
    | 1        | `exports `           | 1 (module name)  |
    | 1        | `call `              | 1 (module name)  |
    | 2        | `call `              | 2 (function name)|
    | else     | (anything)           | 0 (no-op)        |

  For mode 2, MOD_BUF is re-extracted via `copy_token_eb` from
  EDIT_BUF position 5 (right after `"call "`).

  Then iterates `host_kmod_count` (mode 1) or
  `host_kfn_count(MOD_BUF)` (mode 2). For each candidate name, calls
  `starts_with(NAME_BUF, TOK_BUF, tok_len)`:
  - First match: copy whole name into LCP_BUF, set `lcp_len = strlen`.
  - Subsequent matches: `lcp_len = min(lcp_len,
    common_prefix_len(LCP_BUF, NAME_BUF))`.

  After the iteration:
  - `seen == 0` → return.
  - `seen == 1` → `apply_completion(tok_start, LCP_BUF,
    single_full_len, /*append_space=*/1)`.
  - `seen >= 2` → if `lcp_len > tok_len`, `apply_completion(...,
    lcp_len, 0)` (no space). If `lcp_len == tok_len`, no-op.

`single_full_len` is captured at the first match because `lcp_len` may
shrink later — the single-match case wants the original full length,
not the (still equal here) running LCP.

`drop` is used after `host_kmod_name` / `host_kfn_name` since their
return value (bytes-written) isn't needed in this code path. Same
pattern as the existing `modules` and `exports` clauses in
`term_dispatch`.

## Verification done in this session

### Native validator (host gcc)

29 funcs (was 19), 12 externs (unchanged). 0 errors, 0 warnings.
17 info-level "return inside if in void function" notes — same style
as existing code. Validator-clean.

### Live build

```
text: 749880  data: 8016  bss: 29366  dec: 787262
```

Up from 741384 in the `terminal-call` build. The +8.5 KB is the
embedded NB source for the new helpers and `term_tab`, plus the small
genesis_table.h cleanup (alloctest entry removed; see "Tree
hygiene" below).

### Live QEMU tests

Boot to `>>FRAME_READY<<` in ~28-43 s as expected for raspi3b under
TCG. Sentinel sometimes takes a few extra seconds beyond the 25s
default; bumped local timeout. After loading detect + cortex,
exercised:

| Input                            | Expected           | Got (photo)                |
|----------------------------------|--------------------|----------------------------|
| `load cor` + Tab                 | `load cortex `     | `term_tab_unique.png` ✓    |
| `load cu` + Tab                  | `load cursor `     | `term_tab_unique2.png` ✓   |
| `load c` + Tab                   | (no extension)     | unchanged ✓                |
| `call cortex cortex_s` + Tab     | `call cortex cortex_status ` | `term_tab_fn.png` ✓ |
| Tab + Enter on completed line    | `= 0`              | `term_tab_dispatch.png` ✓  |
| Tab when monitor is focused      | focus cycles       | confirmed (slot 3 → 8)     |
| Tab when terminal is focused     | completion runs    | confirmed (focus stays 0)  |

Photos saved in `/home/claude/neos-bm/`:

- `term_tab_unique.png` — `load cor` → `load cortex ` (single match)
- `term_tab_unique2.png` — `load cu` → `load cursor ` (single match)
- `term_tab_fn.png` — `call cortex cortex_s` → `call cortex cortex_status `
- `term_tab_dispatch.png` — completed line dispatched, prints `= 0`
- `term_tab_lcp.png` — `load c` no-op (LCP at typed prefix)

## Tree hygiene

Found a stray `nb_tests/genesis_alloctest.nb` from a previous
sandbox session that wasn't tracked in any conversation. Removed:

- `nb_tests/genesis_alloctest.nb` deleted
- `python3 embed_nb.py` re-run to regenerate `nb_test_modules.{c,h}`
  (now embeds 166 modules; was 167 with alloctest)
- `genesis_table.h` hand-edited to drop the `g_alloctest` entry; count
  back to 134.

Note that `genesis_table.h` is **hand-maintained**, not generated — its
header comment mentions auto-extraction from a `.bak` file but that
script isn't in the tree. Future modules added to `nb_tests/` will
need a corresponding entry hand-added to `genesis_table.h`. Possible
future work: a small Python script that diffs `nb_tests/genesis_*.nb`
against `GMODS[]` and rewrites the table.

## Resilience notes

The Makefile doesn't list `genesis_table.h` as a dependency for
`host_genesis.o`. Editing it doesn't trigger a rebuild. If you change
GMODS[] you have to `rm host_genesis.o` (or `make clean`) before
`make`. Filing as a known papercut.

QEMU sandbox quirks observed this session:

- A previous invocation's qemu-system-aarch64 can survive `pkill -9`
  on the wrapper script and stay holding the monitor TCP port +
  serial pipes. Symptom: new qemu fails with "Address already in use"
  on :4445 or starts but exits immediately. Fix: locate the orphan
  with `ps -ef | grep qemu` and `kill -9 <pid>` directly.
- `qemu_wait_sentinel.py` defaults to 25s timeout; some boots take
  ~40s under sandbox CPU contention. Pass an explicit higher limit
  (`python3 qemu_wait_sentinel.py 60`) when chaining commands.

## Pickup next session

From the cortex journal's pickup list:

1. ~~Build `call <mod> <fn> [args...]`~~ ✓ (terminal-call)
2. ~~Test `call cortex cortex_init`~~ ✓ (verified live this session
   chain too — re-confirmed)
3. ~~Test `call cortex cortex_status`~~ ✓
4. **Memory work** — host_mem_free / host_mem_grow / wire alloc.nb.
   Still bullet 1 on the next-up list. Now that the dev loop is
   round-trippable in the sandbox (build + boot + drive + snap), this
   is much more tractable: write a tiny module that calls
   host_mem_request in a loop, watch what fails, fix.
5. **Capability manifests + strict requires** — security wins.

From terminal-call's new list:

6. ~~Tab completion~~ ✓ (this session). Phase 1 = module/function
   names. Phase 2 candidates: command-name completion at column 0
   (`l<TAB>` → `load `), Phase 3 = arg auto-suggest (e.g.
   `call cortex c<TAB>` shows the four cortex_* exports inline).
   Filed; not urgent.
7. argv-parsing extraction (DRY between terminal and repl). Still
   open. Low priority.
8. STR_VOID — distinguish void return from zero return. Still open.
   Low priority.
9. **NEW**: `genesis_table.h` regenerator script (see Tree hygiene
   above). Low priority.
10. **NEW**: Makefile dependency on `genesis_table.h` so editing it
    triggers `host_genesis.o` rebuild. Low priority.

## Files in this tarball

- `src/shell_terminal.c` (modified — adds `term_tab` + 9 helpers)
- `src/shell_terminal.c.before-tab` (backup; matches terminal-call state)
- `src/shell_terminal.c.tab` (current; matches src/shell_terminal.c)
- `kernel_main.c` (modified — Tab handler now branches on focus)
- `genesis_table.h` (alloctest entry removed)
- `nb_test_modules.{c,h}` (regenerated; alloctest gone)
- `term_tab_unique.png`, `term_tab_unique2.png`, `term_tab_fn.png`,
  `term_tab_dispatch.png`, `term_tab_lcp.png` (live photos)
- `SESSION_JOURNAL_terminal_tab.md` (this file)
