# NEos session — modwire: cron + checksum + canary, plus extern_tramp fix

Picks up from `SESSION_JOURNAL_block.md`. The user asked: "try a few
more modules wired up." Picked three system-services-tier modules
that demonstrate *cooperative* behavior, not just standalone loading.

Tarball: **`neos-bm-pi3b-modwire.tar.gz`**.

## What ships

Three new NB modules registered:

- **`cron`** — timed job scheduler. `cron_every(ms)`, `cron_tick(dt)`,
  `cron_fired -> id`. Decrements timers every frame; reports which
  job fired this tick.
- **`checksum`** — CRC32/Adler32/FNV. `crc32(addr, length) -> i32`.
  Pure functions, no state. Wired but not called from NB this iter
  (kernel computes CRC32 in C from the persist log directly; using
  checksum from NB needs cross-module memory-write, deferred).
- **`canary`** — heap corruption detector. `cn_place(addr) -> id`,
  `cn_check_all -> violations`. Places known patterns at given
  addresses; checks all canaries on demand.

Plus three modules from the wiretest iteration (alloc, watchdog) and
this iteration's (cron, checksum, canary) form a "system services"
tier — pure NB, no host deps, all standalone. Total mod count
goes from 25 to 28 (sysinfo NEos panel auto-updated to `mods:28`).

## Live cooperation: the heartbeat

Every 5 seconds, the kernel emits a health line:

```
[cron] heartbeat job id=0, every 5000ms
[canary] placed id=0 at addr=1024

[health] frame=31  crc32(persist[0..64])=0x54ec0f1e canary_violations=0
[health] frame=60  crc32(persist[0..64])=0x54ec0f1e canary_violations=0
[health] frame=90  crc32(persist[0..64])=0x54ec0f1e canary_violations=0
... every ~5s, frames 31, 60, 90, 122, 151, 182, 213, 247, 277, 307
```

What's happening per heartbeat:
1. Kernel computes `dt_ms` since last frame
2. Calls `cron.cron_tick(dt)` → cron decrements all active job timers
3. Calls `cron.cron_fired` → returns the id of any job that hit zero
4. If it's our heartbeat id: kernel reads LBA 0 of the persist log,
   computes CRC32 in C
5. Calls `canary.cn_check_all` → returns count of violations
6. Prints the health line

The CRC stays at `0x54ec0f1e` — persist log unchanged since boot. The
canary stays intact (0 violations). The cadence (~30 frames between
fires, ~5s wall clock) confirms cron's timer accounting is correct.

## Bug found and fixed

The new `register_app_name` export takes 9 i32 params (idx + 8 name
bytes). When the kernel called it, every shell module's `_register`
trapped:

```
shell: trap in terminal.term_register: term_register: host
       register_app_name trapped (-1)
```

Root cause: `extern_tramp` in `shell_host.c` had a hardcoded **8-param
limit**:

```c
wasm_val args[8] = {0};
if (ec->n_params > 8) return -1; /* should never happen */
```

The "should never happen" comment was prophetic. Bumped to 16 params.
Fix:

```c
wasm_val args[16] = {0};
if (ec->n_params > 16) return -1;
```

This bug was latent — register_app_name has been there since the
autoreg iteration. The autoreg iteration's apparent success was
because the **9-param call was traceably dispatched but actually
trapping** — and the registry was being filled by the geom call
(which IS 7 params, under the limit) but missing names. The names
are stored in module memory, not displayed anywhere C-readable yet
(no `shell_get_program` API), so the failure was invisible.

This iteration surfaced the bug because the boot log includes traps
in the UART output — easy to spot. Fix is surgical: 8→16 in one place.

## Why these three modules

Each plays a different role:

- **cron** = control flow (when to do things)
- **checksum** = computation (deterministic functions over data)
- **canary** = safety (verifying invariants)

Combined with the existing **alloc** + **watchdog** + **persist BLOCK**,
that's enough primitives for a real system service: schedule periodic
integrity checks, hash data, detect corruption, time out runaway tasks,
allocate memory dynamically, persist results.

The next obvious composition: a "fsck"-style module that periodically
validates the persist log structure, recomputes its CRC, and logs to
persist if integrity drifts. All NB-side except final disk I/O.

## Files in this tarball

- `kernel_main.c` — added cron/checksum/canary to apps[]; init calls;
  cron_every(5000) for heartbeat; cn_place(1024); per-frame cron tick
  + heartbeat dispatch + CRC + canary check + health line print
- `src/shell_host.c` — extern_tramp param limit 8→16
- `*.before-modwire` backups for kernel_main.c + shell_host.c
- 1 verification PNG (modwire.png — desktop with `mods:28`)

## Pickup list

- ~~**More modules wired up**~~ ✓ Done.
- **`shell_get_program` API** — would let kernel/winedit read
  registry names; also unblocks NB-side checksum (passing arbitrary
  bytes from one module to another)
- **EMMC validation on real Pi 3B** — hardware
- **Wraparound + compaction** for persist BLOCK — when log fills
- **Phase 2 registry** — generic kind=APP/KEY/THEME
- **Help text expansion** — cosmetic
- **`text` removal** — cosmetic
- Per-instance arc — paused for browser
