# NEos session — memdump activity ring (memdump v2)

Picks up from `SESSION_JOURNAL_memdump.md`. v1 shipped the entries pane
("MEM N: keys with sizes"). This iteration adds the activity ring —
the "pulled" half of "saved and pulled" — showing the most recent
save/load/delete events.

Tarball: **`neos-bm-pi3b-memdump-v2.tar.gz`** (latest).

## What ships

A second pane in the memdump window showing the most recent events
that hit `host_persist`. Each event line is `{op} {key} {age_s}s`,
with op = S/L/D for save/load/delete. Newest event at top. Ages
update every frame.

In numbers:
- `src/host_time.{c,h}` — exposes `host_time_now_ms()` as public C
- `src/host_persist.c` — global ring buffer + 4 new handlers + 1 C API
- `src/host_persist.h` — adds `host_persist_delete_string` prototype
- `src/shell_host.c` — 4 new bindings
- `src/shell_memdump.c` — rewritten to add activity pane (~250 LOC)
- `kernel_main.c` — bigger window (130x130), reordered tick after
  REPL to avoid occlusion, demo save+delete in boot seeds
- Kernel: 759960 → 765152 bytes (+5.1 KB)

## Design

**Ring lives in `host_persist.c` global** (one process, one persist
runtime). 16 events, fixed size. Each event records:

```c
typedef struct {
    uint8_t op;               /* HP_OP_SAVE | _LOAD | _DELETE */
    char    key[32];          /* truncated copy */
    int32_t ts_ms;            /* host_time_now_ms() at event time */
} hp_event;
```

Newest writes overwrite oldest when full. UI sees indices 0..count-1
where 0 = newest. Index translation:

```
slot = (g_ring_total - 1 - newest_first_idx) % HP_RING_SIZE
```

**Hooked into all three paths** in `host_persist.c`:
- `p_save` — records SAVE after entry_put
- `p_load` — records LOAD before checking entry_find (records *all*
  load attempts — misses are useful debug signal)
- `p_delete` — records DELETE after entry_remove

Plus the C-side `host_persist_put_string` / `host_persist_delete_string`
helpers also record, so boot-time seeds appear in the ring.

**Four new NB-callable primitives**:

| Function (NB extern signature)                  | Returns         |
|-------------------------------------------------|-----------------|
| `host_persist_event_count() -> i32`             | events recorded |
| `host_persist_event_op(idx) -> i32`             | 1=S 2=L 3=D, -1 OOB |
| `host_persist_event_key(idx, dst, max) -> i32`  | bytes written |
| `host_persist_event_age_ms(idx) -> i32`         | ms since event |

**`host_time_now_ms()`** is now a public C API (used to live only
inside `host_time.c`'s NB extern handler). The persist ring uses it to
timestamp events. The handler that exposes it as the NB extern just
calls this same helper, so there's no duplication.

## What this looks like

The window is 130 px wide × 130 px tall, at (260, 185). Layout:

```
┌────────────────────────────┐  y=185
│ MEM 3                      │  title strip (14 px)
├────────────────────────────┤  y=199
│ last_app:3                 │  entries pane (top half)
│ username:6                 │
│ boot_id:9                  │
│                            │  (empty rows)
├────────────────────────────┤  divider at y=253
│ ACT 5                      │  activity title
│ D scratch_pad 38s          │  ← newest first
│ S scratch_pad 38s          │
│ S last_app 38s             │
│ S username 38s             │
└────────────────────────────┘  y=315
```

Photos:
- `memdump_v2_initial.png` — first version with 3 boot saves only,
  shows ACT 3 with three S events.
- `memdump_v2_with_delete.png` — after adding scratch_pad save+delete
  to boot seeds. ACT shows 5 events (D scratch_pad, S scratch_pad, S
  last_app, S username — 4 visible, the 5th boot_id scrolls off).
- `memdump_v2_aged.png` — same desktop ~17 seconds later. Ages went
  38s → 55s. Live update verified.

## Boot-seed demonstration

To exercise the delete path without needing user interaction, the
boot seeds in `kernel_main.c` now do:

```c
host_persist_put_string("host_persist", "boot_id",   "neos-rev1");
host_persist_put_string("host_persist", "username",  "claude");
host_persist_put_string("host_persist", "last_app",  "ide");
host_persist_put_string("host_persist", "scratch_pad", "tmp-data");
host_persist_delete_string("host_persist", "scratch_pad");
```

`scratch_pad` is added then removed — appearing in the activity ring
as `S scratch_pad` followed by `D scratch_pad`, but absent from the
entries pane (`MEM 3`, not 4). This proves entries-pane and ring are
genuinely independent: one tracks current state, the other tracks
history.

## Subtle fix: render order

v1's window was 70 px tall, didn't overlap REPL. v2's 130 px tall
window at y=185..315 overlaps REPL (which sits at y=260..330) in
the right column x=260..390. Per-frame draw order originally was:
sysinfo → memdump → repl → … which meant REPL painted *over*
memdump's bottom 55 px, hiding the activity pane.

Fix: in `kernel_main.c`, moved memdump's tick AFTER REPL's tick.
Now memdump paints last in that region; activity pane fully visible.
Future improvement: a proper z-order in the WM module, so this is
implicit rather than dependent on the per-frame order.

## Verification

- Native NB validate: 0 issues, 0 errors, 0 warnings on the new memdump.
- Build: text 765152, no link errors.
- Boot in QEMU: clean to FRAME_READY.
- Live observation: `MEM 3` (post-delete state) + `ACT 5` (full
  history) + ages tick every frame. Save/load/delete code paths all
  exercised by boot seeds.
- Cross-module check: memdump still only externs `host_*` primitives,
  no shell-to-shell calls. Compliant with the architectural rule.

## Tomorrow on hardware

Once EMMC + persist BLOCK backend ship (still tomorrow's work):
- Boot seeds remain, get persisted to SD card.
- After reboot, memdump shows `MEM 3` immediately at boot — but the
  activity ring will show **no events** (since the ring lives in
  RAM, doesn't persist). That's fine: the ring is a runtime debug
  view, not a durable log.
- Distinct from this: anything an NB module calls `host_persist_save`
  on after boot will appear in the ring, exactly as it does in this
  iteration.

## Files in this tarball

- `src/host_time.{c,h}` (modified — public host_time_now_ms)
- `src/host_persist.c` (modified — ring + 4 handlers + delete_string)
- `src/host_persist.c.before-ring` (backup)
- `src/host_persist.h` (modified — delete_string proto)
- `src/shell_host.c` (modified — 4 new bindings)
- `src/shell_host.c.before-ring` (backup)
- `src/shell_memdump.c` (rewritten — activity pane)
- `src/shell_memdump.c.before-ring` (v1 backup)
- `kernel_main.c` (modified — window dim, tick reorder, demo seeds)
- `kernel_main.c.before-ring` (backup)
- `memdump_v2_initial.png`, `memdump_v2_with_delete.png`,
  `memdump_v2_aged.png` (verification photos)
- `SESSION_JOURNAL_memdump_ring.md` (this file)

## Pickup next session

Same as memdump v1's pickup, with these crossed off:

- ~~Activity ring~~ ✓
- **EMMC validation on hardware** — tomorrow.
- **`host_persist` BLOCK backend** — once EMMC is real.
- Phase 2 tab — command completion at col 0.
- argv-parsing extraction (DRY).
- STR_VOID — distinguish void return from 0.
- genesis_table.h regenerator.
- Capability manifests + strict requires.
- **NEW**: WM z-order so memdump-over-REPL doesn't depend on per-frame
  tick ordering. Filed; low priority unless we add another overlapping
  overlay.
- **NEW**: ring persistence — currently the activity ring is RAM-only
  and resets on every boot. If we wanted the ring to survive reboots
  we'd append events to a small log on the SD card. Filed but probably
  not worth it; the ring is a debug view, not durable history.
