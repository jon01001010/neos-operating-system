# NEos session — host_persist BLOCK backend

Picks up from `SESSION_JOURNAL_autoreg.md`. The BLOCK persistence
backend has been on the pickup list since iteration 6. Time to
close it.

Tarball: **`neos-bm-pi3b-block.tar.gz`**.

## What ships

A new persistence backend in `host_persist`: `HOST_PERSIST_BACKEND_BLOCK`.
Every put/del operation now also writes an append-only log entry to
a `pi_block_dev`. On boot, the log replays into the in-memory hash,
restoring all entries.

In QEMU the disk is a 64 KB ramdisk (loses content on reboot — that's
fine, we're testing the pipeline). On real Pi 3B with EMMC, the same
code path writes to physical SD card sectors and persists across
power cycles.

## Wire format

Each log entry on disk:
```
+0:  op (1 byte)         — 0x01 = PUT, 0x02 = DEL
+1:  klen (4 bytes LE)
+5:  key bytes (klen)
+5+klen:    vlen (4 bytes LE)
+9+klen:    value bytes (vlen)
```

End-of-log marker: any 0x00 op byte. Sectors are zero-initialized
on the ramdisk (and zeroed by `block_flush_buf`'s padding), so
replay walks until it hits a NUL op.

A subtle bug found in the first attempt: the in-memory enum had
`HP_OP_PUT = 0`, but on-disk encoding used the same value, so 0x00
ambiguously meant both "this is a PUT entry" AND "end of log."
Fixed by shifting the on-disk codes by 1: `HP_BLOCK_OP_PUT = 0x01`,
`HP_BLOCK_OP_DEL = 0x02`. The in-memory `HP_OP_*` enum is unchanged.

## Architecture

```
[NB module: host_persist accessor (save/load/list)]
          │
          ▼
[host_persist.c — in-RAM hash map (working — unchanged)]
          │
          ▼  (NEW)
[block_append_put / block_append_del]
          │
          ▼
[host_persist_block_read/write callbacks]
          │
          ▼
[pi_block_dev (ramdisk in QEMU, EMMC on real Pi)]
```

The host_persist module doesn't know about pi_block. It receives
two function pointers and a context. The kernel wires them up. Same
abstraction shape as the existing `mem_read`/`mem_write` callbacks.

## Sector buffer

`hp_state` gains a 512-byte `blk_buf` plus `blk_buf_used` and
`blk_write_off`. Writes accumulate into `blk_buf`; when full, the
buffer is padded with zeros and flushed to the next LBA. After each
put/del completes, `block_sync` flushes the partial sector and
rewinds `blk_write_off` so the next append continues at the right
position.

Trade-off: every save costs at least one 512-byte sector write,
even for tiny values. Acceptable — saves are infrequent (boot-time
seeds, user-triggered).

## Verification

Boot log:

```
[ramdisk] 128 blocks (64 KB) for persist BLOCK backend
[persist] BLOCK backend: 128 blocks reserved for log
[persist] ramdisk LBA 0 (first 64 bytes):
  01070000 00626f6f 745f6964 09000000
  6e656f73 2d726576 31010800 00007573
  65726e61 6d650600 0000636c 61756465
  01080000 006c6173 745f6170 70030000
[persist] entry 0: op=PUT key="boot_id"     vlen=9
[persist] entry 1: op=PUT key="username"    vlen=6
[persist] entry 2: op=PUT key="last_app"    vlen=3
[persist] entry 3: op=PUT key="scratch_pad" vlen=8
[persist] entry 4: op=DEL key="scratch_pad" vlen=0
```

Decoding the hex by hand:

```
01 07 00 00 00 ▸ op=PUT, klen=7
"boot_id"
09 00 00 00    ▸ vlen=9
"neos-rev1"
01 08 00 00 00 ▸ op=PUT, klen=8
"username"
06 00 00 00    ▸ vlen=6
"claude"
01 08 00 00 00 ▸ op=PUT, klen=8
"last_app"
03 00 00 00    ▸ vlen=3 (truncated at 64 bytes — full bytes "ide")
```

The kernel-side walker confirms all 5 entries (4 PUT + 1 DEL)
parsed correctly from the on-disk log. The in-memory hash sees
the same 4 live entries (boot_id, username, last_app, with
scratch_pad PUT-then-DEL canceling out) — visible in the MEM 3
panel of the desktop snap.

## Files in this tarball

- `src/host_persist.h` — `HOST_PERSIST_BACKEND_BLOCK` enum +
  `block_read`/`block_write`/`block_ctx`/`block_start_lba`/
  `block_lba_count` config fields
- `src/host_persist.c` — block_flush_buf, block_append,
  block_append_u32, block_sync, block_append_put, block_append_del,
  block_replay (~150 LOC). All 4 hooks (save, delete, put_string,
  delete_string) wired to call the BLOCK functions. Init path runs
  block_replay on startup. New `HP_BLOCK_OP_PUT/DEL` defines.
- `src/shell_host.h` — `persist_block_*` fields in shell_config
- `src/shell_host.c` — selects BLOCK backend when block_read is set
- `kernel_main.c` — 64 KB ramdisk fallback when EMMC fails;
  shell_config.persist_block_* wiring; verification dump (first 64
  bytes of LBA 0 + entry walk)
- `*.before-block` backups
- 1 verification PNG (block_persist_works.png — desktop with
  BLOCK backend live)

## What this enables (and doesn't)

**On real Pi 3B**: this is the software-side complete path. The
EMMC driver is already written (~640 LOC in `pi_emmc.c`). Boot,
plug in an SD card, persist actually persists. EMMC validation on
hardware is the only remaining step.

**In QEMU**: persistence within a boot is real. The hash gets
populated, every save lands on the ramdisk, replay rebuilds from
the ramdisk on subsequent calls within the same session. Across
QEMU restarts the ramdisk clears — that's expected; QEMU's SDHCI
emulation has the CMD_DONE wall (documented in the emmc_qemu
journal) that prevents real EMMC use.

**What's not done**:
- Wraparound when the log fills (currently fails; need compaction)
- A header sector with read/write heads (currently uses sentinel
  byte; works but is a hack for >64KB use)
- Dual-boot replay test in QEMU (would need a host-file-backed
  ramdisk that survives QEMU restart — a small enhancement)
- EMMC validation on real hardware (pending Pi 3B with SD card)

## Pickup list

- ~~**`host_persist BLOCK backend`**~~ ✓ Done.
- **EMMC validation on real Pi 3B** — hardware. The end of the
  persistence story.
- **Wraparound + compaction** — when the log fills, copy live
  entries to a fresh region and reset the write head. Future iter.
- **Help text expansion** — cosmetic, still in the queue
- **Phase 2 registry** — generic kind=APP/KEY/THEME rows
- **`text` removal** — cosmetic cleanup; nothing uses it after
  repltext
- Per-instance arc — paused for browser
