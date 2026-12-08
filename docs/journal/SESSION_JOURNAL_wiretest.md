# NEos session — wire up alloc + watchdog (loader test)

Picks up from `SESSION_JOURNAL_closeall.md`. The user wanted a
small dry-run before the BLOCK persistence iteration: pick two NB
modules currently sitting unwired and prove the loader handles
them cleanly. This validates the end-to-end path that the
upcoming `host_persist BLOCK backend` will exercise.

Tarball: **`neos-bm-pi3b-wiretest.tar.gz`**.

## What ships

Two NB modules added to `kernel_main.c`'s `apps[]` table:

- **`alloc`** — free-list heap allocator from `nb_tests/genesis_alloc.nb`.
  Exports `mem_init`, `mem_alloc(size)`, `mem_free(ptr)`. No external
  callers yet — registered as a building block for any future module
  that wants dynamic memory.
- **`watchdog`** — timeout guardian from `nb_tests/genesis_watchdog.nb`.
  Exports `wd_init`, `wd_set(pid, timeout_ms) -> id`, `wd_check(id, dt_ms) -> bool`,
  `wd_pet(id)`, plus accessors. Used immediately as a smoke test.

Both modules' source was already embedded in `nb_test_modules.c`
(auto-generated from cortex_modules / nb_tests via embed_nb.py),
just unwired. Adding them was 2 lines in apps[] plus init calls.

## Watchdog smoke test

The kernel sets up two watchdogs at boot:

```
[watchdog] short=0 (100ms) long=1 (30000ms)
```

Per-frame, the kernel:
- Reads `host_time_now_ms()`, computes `dt` since last frame
- Calls `wd_check(short, dt)` and `wd_check(long, dt)`
- Pets `long` so it stays alive
- Logs the first time each fires (one-shot to avoid spam)

`short` is intentionally never petted — its 100ms timeout
guarantees it fires within a few frames. `long` is petted every
frame, so it should never fire during a normal session.

Boot log:
```
[watchdog] short=0 (100ms) long=1 (30000ms)
[watchdog] wd_short id=0 fired (100ms timeout) — wiring works
```

That's the complete end-to-end path:
1. Kernel loaded the new module (`load watchdog ... ok`)
2. Module's NB code ran `wd_init`
3. Kernel called `wd_set` and got valid IDs back
4. Kernel calls `wd_check` per frame with the real-clock dt
5. Watchdog's NB code accumulates dt, returns 1 when threshold
   crossed
6. Kernel observed and logged the timeout

This is exactly the call path any future module will use. The
loader, the call dispatch, the cross-language boundary
(NB→host_time, host→NB) all work the same way they always have —
adding two new modules to apps[] was uneventful.

## Boot status

`[NEos] 24/24 apps loaded` (was 22/22). Both new modules counted.
No warnings, no failures. Desktop renders identically (cosmetic
note: monitor still hardcodes "mods:21" in its label — not updated
to reflect the new total. Cosmetic, fix later if it bothers).

## Why this matters for BLOCK persistence

The plan: `host_persist` gains a new backend `BLOCK` that writes
the put/del log to a `pi_block_dev` (ramdisk in QEMU, EMMC on
hardware). That requires:

1. New backend code in `host_persist.c` — pure C
2. Wiring to `pi_block_dev` — already exists in `kernel_main.c`
3. The persist NB API surface stays the same — apps using
   `host_persist_save` / `host_persist_load` etc. don't change

So the BLOCK backend doesn't add a new NB module per se; it's a
backend variant of an existing host module. **But** if at any
point we want a thin NB-side persist helper (e.g. a "pool"
allocator that lives on disk, or per-app namespace prefixes),
that would be a new NB module — and this iteration proves
adding them is uneventful.

## Files in this tarball

- `kernel_main.c` — apps[] entries for alloc + watchdog; init
  calls; per-frame watchdog wiring; `#include "host_time.h"`
- `*.before-wiretest` backup
- 1 verification PNG (wiretest.png — desktop with `[NEos] 24/24
  apps loaded`)

## Pickup list (next iteration)

- **`host_persist BLOCK backend`** — the actual goal. Plan:
  - Add `HOST_PERSIST_BACKEND_BLOCK` enum value
  - Backend writer that serializes put/del log to LBAs
  - Boot-time replay: read existing log → reconstruct in-memory hash
  - Wire `pi_block_dev` (ramdisk in QEMU, EMMC on hardware)
  - Verify in QEMU with ramdisk fallback
  - ~200 LOC

- **EMMC validation on real Pi 3B** — hardware pending
- **Help text expansion** — cosmetic
- **Monitor's hardcoded "mods:21"** — cosmetic, would be nice to
  read it from kernel state instead
- Per-instance arc — paused for browser
