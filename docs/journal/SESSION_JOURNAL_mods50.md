# NEos session — to 50: bulk module load

Picks up from `SESSION_JOURNAL_strargs.md`. The user's ask: "import
more modules can we get to 50?" We were at 30. Plus 20 = 50.

Tarball: **`neos-bm-pi3b-mods50.tar.gz`**.

## What ships

20 new NB modules added to `kernel_main.c`'s `apps[]` table. Each
was already embedded as a `genesis_<name>_nb_source` symbol in
`nb_test_modules.c` from prior runs of `embed_nb.py` — the iteration
was just selecting which ones to wire and adding them.

The 20:

**Data structures** (9): bitset, deque, graph, grid, heap, hset,
json, ini, path

**Math** (3): math, rand, matrix

**System** (5): env, epoch, event, lock, debug

**UX/IO** (3): bitmap, fetch, acl

The original picks were `color` and `input` for the last two slots,
both failed:

- **`color`**: emits NULL bytecode despite parse + validate
  succeeding. Uses `f2i`/`i2f`/`fmul`/`fdiv`/`fgt`/`flt`/`fsub`
  float ops the bytecode emitter doesn't implement (bug, not in
  scope to fix here). Replaced with `acl`.
- **`input`**: name collision. `shell_create` already loads an
  "input" NB module from `host_input_nb_source` because
  `enable_input` is on by default. Trying to register a second
  module with the same name returns `K_ERR_DUPLICATE`. Replaced
  with `bitmap`.

The replacements were chosen via a small standalone test harness
(`/tmp/td3.c`) that walks each candidate through parse → validate
→ emit, prints PASS/FAIL. Lets us know in advance which modules
the loader will accept without a full QEMU boot cycle.

## Verification

Boot log:
```
load wm        ... ok
load registry  ... ok
... (50 lines)
load fetch     ... ok
[NEos] 50/50 apps loaded
```

NEos panel: `mods:50` (was 30).

End-to-end test from the IDE Ctrl-T runner:
- `cron cron_count` → `= 1`     (existing module, still works)
- `rand rand_next`  → `= 0`     (new module, default seed = 0)
- `bitset bs_count 0` → `= 0`   (new module, accepts arg)

Three of the new modules verified callable. The rest are loaded
into the kernel registry; whether their internal logic works is
each module's own concern.

## What was added to kernel_main.c

```c
{ "bitset",   genesis_bitset_nb_source   },
{ "deque",    genesis_deque_nb_source    },
{ "graph",    genesis_graph_nb_source    },
{ "grid",     genesis_grid_nb_source     },
{ "heap",     genesis_heap_nb_source     },
{ "hset",     genesis_hset_nb_source     },
{ "json",     genesis_json_nb_source     },
{ "ini",      genesis_ini_nb_source      },
{ "path",     genesis_path_nb_source     },
{ "acl",      genesis_acl_nb_source      },  // replaces color
{ "math",     genesis_math_nb_source     },
{ "rand",     genesis_rand_nb_source     },
{ "env",      genesis_env_nb_source      },
{ "epoch",    genesis_epoch_nb_source    },
{ "event",    genesis_event_nb_source    },
{ "lock",     genesis_lock_nb_source     },
{ "debug",    genesis_debug_nb_source    },
{ "matrix",   genesis_matrix_nb_source   },
{ "bitmap",   genesis_bitmap_nb_source   },  // replaces input
{ "fetch",    genesis_fetch_nb_source    },
```

Plus a verbose load-failure log: previously `... FAIL` told you
nothing; now `... fail rc=N (pass M)` shows the kernel error code
and which load pass it failed on. Fix not gated on knowing what -1
meant — sees what's persistent.

## Observations from the run

The kernel handles 50 modules in apps[] as easily as it handled
30. Load is uneventful — passes 0 and 1 cover everything. No new
traps. Health check still ticks every 5s. Boot time roughly
unchanged.

Memory: `bss` up from 95KB to 95KB (each module's runtime memory
is allocated on first use, not at registration). No bumping
loaded_idx[64] needed; 50 < 64.

## Files in this tarball

- `kernel_main.c` — 20 new entries in apps[], verbose load-fail log
- `*.before-mods50` backup
- 4 verification PNGs (mods50.png, mods50_cron.png, mods50_rand2.png,
  mods50_bitset2.png)

## What didn't make it (yet)

- **`color`** module: emit-fails on float ops; bytecode emitter
  missing the f32 instruction family. Real fix is implementing
  those in nb_emit_bytecode.c — separate iteration.
- **`input`** as a new module name: collides with the host_input
  shim. Could rename ours to `inputq` or similar if we want both.

## Pickup list

- ~~**To 50 modules**~~ ✓ Done.
- **Float ops in nb_emit_bytecode** — would unblock color and any
  other module with f32 math
- **`shell_get_program` API** — still pending
- **fnreg + IDE help** — would let the IDE list/describe the now-50
  callable modules
- **EMMC validation on real Pi 3B** — hardware
- Per-instance arc — paused for browser
