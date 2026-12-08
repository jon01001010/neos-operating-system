# NEos session — repl decoupled from text; decross audit closed

Picks up from `SESSION_JOURNAL_uxpolish.md`. Repl was the last
shell module calling into another shell module's state — 6 calls
into `text` (a gap-buffer module from genesis_text). Closed by
moving repl's output buffer into its own NB memory.

Tarball: **`neos-bm-pi3b-repltext.tar.gz`**.

## What ships

Repl now stores its output (the running history of commands and
their results) in a flat byte buffer at offset 8192 in its own
linear memory. 8 KB capacity, ~80 lines × 100 chars. Append-only.
When full, the oldest 1 KB is trimmed via in-place memmove.

Six external calls dropped:
- `txt_new()` → just `out_len = 0`
- `txt_insert(id, pos, ch)` → `OUT_BUF[out_len++] = ch`
- `txt_char(id, pos)` → `OUT_BUF[pos]`
- `txt_len(id)` → `out_len`
- `txt_line(id, n)` → `out_line_start(n)` walks OUT_BUF counting newlines
- `txt_line_count(id)` → `out_line_count()` walks OUT_BUF counting newlines

Two new internal NB helpers (`out_line_start`, `out_line_count`)
plus a trim helper (`out_trim`) implement the line operations
directly on the flat buffer. The render path's per-line/per-byte
loops in `repl_tick` now read straight from `OUT_BUF` instead of
calling into `text`.

## Numbers

- 6 extern declarations dropped from `shell_repl.c`
- 3 new internal helpers (~70 LOC of NB)
- 4 functions touched: `repl_init`, `out_putc`, `out_append`,
  `repl_tick` (render block)
- 0 changes to host or kernel — purely a shell-internal cleanup

## Final cross-module audit

Scanned all shell modules' externs for non-`host_*` entries:

```
desktop:
  wm_close
  wm_draw_frames
  wm_open
  wm_set_pos
  wm_set_size
```

That's it. **The decross audit is now fully closed** except for the
documented `desktop → wm` layered exception (which is structural —
desktop is the screen compositor that sits above wm). Every other
shell module is self-contained.

Three iterations to get here:
- **decross** — 5 of 6 modules cleaned (monitor/taskbar/winedit/help/
  terminal/desktop's iteration dispatch); repl→text deferred
- **real-close + launcher + zorder + polish + nbwarn + uxpolish** —
  built on the decross foundation (modules don't share state, so they
  can be created/destroyed/reordered freely)
- **this** — repl→text closed, finishing the original audit

## Verification (in QEMU)

Photos in this tarball:

- **`repltext_initial.png`** — clean boot. 22 modules load (text is
  still loaded since it's in the apps[] list — kept for future use,
  no longer required by any current module).
- **`repltext_after_cmd1.png`** — Ctrl-R focuses repl (taskbar slot
  6 highlighted, MON foc:6). Initial typing of `wm wm_count`.
- **`repltext_settled.png`** — after Enter:
  ```
  > wm wm_count
  = 10
  > _
  ```
  Echoed command, returned value (10 windows, matches MON wins:10),
  next prompt. Buffer accumulating correctly.
- **`repltext_multi.png`** — multiple commands run; auto-scroll
  shows latest output. The flat buffer correctly tracks line count
  and renders the visible portion.

Boot log no longer contains the `'txt_new' but no module provides
it` warning that fired on every boot since the decross iteration —
confirms repl's first-pass load now succeeds without depending on
text being loaded first.

## Why text stays loaded

`text` is still in `apps[]` in `kernel_main.c`. Removed nothing
because:
- It's a "genesis" module — primitive building block, may be
  useful for future apps that need editable text
- Loading cost is small (~few KB)
- Removing it would be a separate decision; this iteration is
  about decoupling, not pruning

## Files in this tarball

- `src/shell_repl.c` — version bumped 2→3; rewritten init,
  out_putc, out_append; added out_trim, out_line_count,
  out_line_start; render block uses flat buffer
- `*.before-repltext` backup
- 4 verification PNGs

## Pickup next session

Pickup list, after this iteration:
- ~~**shell_repl → text decoupling**~~ ✓ Done.
- **Per-instance app state** — biggest open architectural item.
  Currently apps are singletons; two windows of the same app share
  state. Would need per-slot memory pages, per-slot setter
  signatures, deeper redesign. Probably its own multi-iteration arc.
- **Help text could be longer** — cosmetic, current 4-line content
  means scroll is always a no-op.
- EMMC validation, host_persist BLOCK backend — hardware pending.
- **Could now remove text from apps[]** if we want minimal builds.
- **Could rename `out_txt_id` references in old comments** — done in
  this iteration's source comments.
