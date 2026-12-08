# NEos session — memdump (persist inspector window)

User asked for "a view on desktop of memory, a memory module for seeing
what's getting saved and pulled" — meaning the contents of host_persist
key/value storage, displayed live on the desktop.

Tarball: **`neos-bm-pi3b-memdump.tar.gz`** (latest).

## What ships

A new "memdump" desktop window that displays the current host_persist
key/value store: header `MEM <count>` + one line per entry showing
`key:size`. Updates every frame.

In numbers:
- `src/host_persist.c` — 3 new observability handlers + 1 public C API
- `src/host_persist.h` — 1 new public prototype
- `src/shell_host.c` — 3 new bindings in the host table
- `src/shell_memdump.{c,h}` — NEW, ~140 LOC, NB module modeled on sysinfo
- `kernel_main.c` — apps list, slot/wm_open, init, per-frame tick, seeding
- `Makefile` — added `src/shell_memdump.c` to NEOS_SRCS
- Kernel grew from 753464 to 759960 bytes (+6.3 KB)

## How it works

**Three new C-side functions in host_persist.c**, exposed as kernel-
registered functions and added to `build_host_bindings`:

| Function (NB extern signature)                  | Returns               |
|-------------------------------------------------|-----------------------|
| `host_persist_count_entries() -> i32`           | number of entries     |
| `host_persist_get_key(idx, dst, max) -> i32`    | bytes written         |
| `host_persist_get_size(idx) -> i32`             | data length, -1 OOB   |

These read from the existing `s->entries` linked list — no new state.
The list is O(N) walk-by-index but N is tiny (UI-bounded), so it's
fine to call from a per-frame render tick.

**The memdump NB module** polls these every frame. Per tick:

1. `host_persist_count_entries()` — N
2. Render header strip "MEM N"
3. For i in 0..min(N, max_rows-1):
   a. `host_persist_get_key(i, KEY_BUF, KEY_MAX)` — fills KEY_BUF
   b. `host_persist_get_size(i)` — gets size
   c. Build "{key}:{size}" in LINE_BUF
   d. `host_draw_str` at the row position
4. If N == 0, render `(empty)`

Layout: 130x70 px window at (260, 185), positioned just below the
sysinfo panel in the right-of-center column. Bottom of memdump
(y=255) touches the top of the IDE region — fits cleanly without
overlap.

## Cross-module rule check

The user's previously-stated rule: **modules don't talk to modules.
Period. All modules — including shells.**

Memdump complies:
- It doesn't call any other shell module's exports.
- All its externs are `host_*` (host_draw_*, host_persist_*).
- The host_persist primitives are kernel-registered via
  `kernel_register_function`, not cross-module exports — they're host
  primitives like host_draw_fill, just with a "host_persist_" prefix.

The pre-existing shell apps still violate this rule (the 14 cross-
module externs from before), but memdump itself adds no new violations
and is properly host-only.

## What this looks like

`memdump_empty.png` — boot screenshot before seeding; window shows
`MEM 0` and `(empty)`.

`memdump_seeded.png` — after seeding three entries:
```
MEM 3
last_app:3   ← "ide", 3 bytes
username:6   ← "claude", 6 bytes
boot_id:9    ← "neos-rev1", 9 bytes
```

Each byte count matches the seed value's length exactly. The kernel
reads them back through the same code path that any NB module would
use, proving the round-trip works.

## Seeding hook for boot-time test data

Added a public C function `host_persist_put_string(module, key, value)`
so kernel_main.c can pre-populate entries at boot. Goes through the
same `entry_put` path that `host_persist_save` uses — entries are
indistinguishable from those that arrived via NB calls.

Three test entries are seeded after `desktop_init`. They prove:
- The observability primitives count correctly (`MEM 3`)
- get_key returns the right key bytes
- get_size returns the right data length

For real usage, code anywhere can call host_persist_save (from NB) or
host_persist_put_string (from C) and the entry shows up in the
memdump window on the next frame.

## What was deliberately NOT done

- **Activity ring**. The user said "saved and pulled" — implying live
  events, not just current state. v1 just shows current state. v2
  could add a ring buffer of recent (timestamp, op, key) tuples and a
  scrolling sub-pane showing them. Filed.
- **desktop_register integration**. Memdump renders as an independent
  overlay (like winedit), not via desktop's app_type dispatch table.
  Lighter integration; future iteration could add it as app_type 11
  if window movement / focus / Ctrl-shortcuts become useful for
  memdump.
- **Click to inspect a value**. v1 only shows sizes. Clicking a key
  to display its data bytes (hex dump?) is v2.
- **Filtering / search**. With more than ~6 entries the window
  truncates; would need scrolling. v2.

## Verification done

### Native validate

`memdump: 0 issues (0 err, 0 warn)`. Validator-clean — no info notes
either, much cleaner than the existing shell modules.

### Live build

```
text: 759960  data: 8136  bss: 29422  dec: 797518
```

Up from 753464 (the EMMC iteration). +6.3 KB for the observability
primitives + memdump module + boot-seed code.

### Live QEMU boot

Boots to `>>FRAME_READY<<` with all 22 apps loaded (was 21 — memdump
added). `wm_open(memdump) -> slot 9`. EMMC line still appears
identically (no regression on the EMMC driver).

Boot is slow under sandbox CPU contention — observed 60-70s vs the
typical 28-40s. Same pattern as the EMMC iteration — Pi 3B + EMMC
init under TCG eats real wall clock. On real hardware will be much
faster.

### Visual verification

Two screenshots, both showing the desktop with the new MEM window
in place:

- `memdump_empty.png` — pre-seed: `MEM 0` / `(empty)`
- `memdump_seeded.png` — post-seed: `MEM 3` with three labeled lines

The byte counts displayed (3, 6, 9) match the seeded value lengths
exactly, proving the read-path through both `host_persist_get_size`
and the NB-side formatting is correct.

## Files in this tarball

- `src/host_persist.c` (modified — adds 3 observability handlers + put_string)
- `src/host_persist.c.before-memdump` (backup)
- `src/host_persist.h` (modified — adds put_string prototype)
- `src/shell_host.c` (modified — 3 new persist binding entries)
- `src/shell_host.c.before-memdump` (backup)
- `src/shell_memdump.c`, `src/shell_memdump.h` (NEW — the NB module)
- `kernel_main.c` (modified — include, slot vars, wm_open, init, tick, seed)
- `kernel_main.c.before-memdump` (backup)
- `Makefile` (modified — `src/shell_memdump.c` added)
- `memdump_empty.png`, `memdump_seeded.png` (verification photos)
- `SESSION_JOURNAL_memdump.md` (this file)

## Pickup next session

From prior journals, still open:

1. **EMMC validation on hardware** — tomorrow.
2. `host_persist` BLOCK backend — wire SD card to persist storage.
3. **Activity ring for memdump** — saved/pulled events, not just state.
4. Phase 2 tab — command-name completion at col 0.
5. argv-parsing extraction (DRY).
6. STR_VOID — distinguish void return from 0.
7. genesis_table.h regenerator script.
8. Capability manifests + strict requires.

The memdump shipping closes the immediate "see what's in storage"
need. Once EMMC + persist BLOCK backend ship tomorrow, the same
memdump window will display real persistent state — survival across
reboots will be visible at a glance because the seeds will appear
immediately rather than coming from the boot-time hook.
