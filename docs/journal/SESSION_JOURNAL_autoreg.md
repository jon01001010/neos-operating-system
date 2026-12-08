# NEos session — apps self-register: registry phase 1

Picks up from `SESSION_JOURNAL_registry.md`. The user observed —
correctly — that the previous "registry" wasn't really a registry,
just a centrally-maintained metadata table. This iteration makes it
real: each app declares its own metadata in its own source, and the
registry fills via self-registration at boot.

Tarball: **`neos-bm-pi3b-autoreg.tar.gz`**.

## What ships

The metadata for app_types 0..10 was previously hardcoded in the
registry's `reg_init` function. Now:

1. **Registry exposes two registration exports**:
   - `register_app_geom(app_type, x, y, w, h, shortcut) -> row_idx`
   - `register_app_name(row_idx, b0..b7)`
2. **Registry's `reg_init` just zeroes the count**. The table starts
   empty.
3. **Each shell module gets a `<name>_register` export**. The body
   calls `register_app_geom` followed by `register_app_name`, passing
   that module's own metadata.
4. **The kernel's load loop calls each `_register`** after all
   modules are loaded.

Result: the metadata flows from the modules into the registry. The
kernel has zero knowledge of any module's name, geometry, or
shortcut.

## The pattern, concretely

In `src/shell_calc.c`:

```nb
// extern i32  register_app_geom(i32, i32, i32, i32, i32, i32)
// extern void register_app_name(i32, i32, i32, i32, i32, i32, i32, i32, i32)

export func calc_register
  local idx
  push 6   push 10  push 75  push 300  push 40  push 6
  call register_app_geom
  set idx
  get idx
  push 99  push 97  push 108  push 99  push 0  push 0  push 0  push 0
  call register_app_name
end
```

That's it. Calc owns its app_type (6), its default geometry, its
shortcut (Ctrl-F = 0x06), and its name ("calc"). To rename calc,
change one source file.

In `kernel_main.c`:

```c
callN(sh, "registry", "reg_init",  0,0,0,0,0, NULL);

callN(sh, "terminal", "term_register",     0,0,0,0,0, NULL);
callN(sh, "monitor",  "mon_register",      0,0,0,0,0, NULL);
callN(sh, "ide",      "ide_register",      0,0,0,0,0, NULL);
// ... 10 modules total
```

The kernel's role: invoke the register exports. It has no metadata
of its own.

## Verification

Boot log:

```
[registry] 10 apps registered:
  app=0  geom=(10,10,300,60)    shortcut=0x01
  app=1  geom=(110,75,90,40)    shortcut=0x02
  app=2  geom=(10,180,250,80)   shortcut=0x0e
  app=3  geom=(200,100,240,160) shortcut=0x08
  app=4  geom=(400,10,230,360)  shortcut=0x04
  app=5  geom=(10,120,110,40)   shortcut=0x00
  app=6  geom=(10,75,300,40)    shortcut=0x06
  app=7  geom=(10,330,250,40)   shortcut=0x00
  app=8  geom=(260,120,130,60)  shortcut=0x00
  app=10 geom=(10,260,300,70)   shortcut=0x12
```

Identical to the previous iteration's hardcoded output. **The data
is the same; the source is different.** Each row was written by the
module it describes.

Launcher confirmation (`autoreg_calc_relaunched.png`):
- Close calc (Ctrl-D `c`)
- Launcher Ctrl-L 6
- Calc reappears at (10, 75, 300, 40) — sourced from
  `calc_register`'s push instructions

## Numbers

- New exports per module: 1 (`<name>_register`)
- 10 modules patched (~12 lines NB each)
- Registry `reg_init` shrunk from 60 lines (hardcoded seeds) to 3
  (just zero count)
- 2 new registry exports: `register_app_geom`, `register_app_name`
- Kernel: 10 new `<name>_register` callN lines, replacing... well,
  nothing — the registry seeding is now distributed

## What this enables

- **Add a new app**: write the module, add to apps[], add a
  `<name>_register` export. The kernel doesn't change. The registry
  doesn't change. The launcher inherits the geometry automatically.
- **Rename an app**: change the bytes in the `register_app_name` call
  in that one module.
- **Move an app's default position**: change six push instructions
  in that one module.

Compare to before: each of those required edits in 2-3 files.

## What's still in C

The `apps[]` table in `kernel_main.c` still lists every module:

```c
{ "wm",       shell_wm_nb_source       },
{ "registry", shell_registry_nb_source },
{ "monitor",  shell_monitor_nb_source  },
// ...
```

This is the only way the embedded NB sources can be discovered —
they're C symbols in the kernel binary. To eliminate this list, you'd
need either a filesystem or compile-time linker section magic. Both
out of scope.

The kernel also still has explicit `<name>_init` calls (separate
from `<name>_register`). The init phase could be further
modularized — modules could declare "I want init at boot" and the
kernel discovers it. But that's another iteration; this one is
about metadata, not lifecycle hooks.

## Pattern recap

The shape that's emerging:

```
host primitive  →  registry exports  →  module's _register export  →  module's main code
(C-side bridge)    (filling the table)   (declaring myself)            (using my metadata)
```

For metadata: module declares once, registry holds it, anyone (kernel,
launcher, future inspector) reads from registry.

The same pattern works for keymap, theme, etc. — phase 2+ from the
discussion.

## Files in this tarball

- `src/shell_registry.c` — `reg_init` shrunk; `register_app_geom`
  + `register_app_name` exports added; public list extended
- `src/shell_terminal.c`, `shell_monitor.c`, `shell_ide.c`,
  `shell_help.c`, `shell_winedit.c`, `shell_clock.c`, `shell_calc.c`,
  `shell_bargraph.c`, `shell_sysinfo.c`, `shell_repl.c` — each gained
  `<name>_register` export + 2 externs
- `kernel_main.c` — registry moved up in apps[]; 10 register calls
  in the init phase; `reg_init` moved before them
- `*.before-register` backups for each modified module
- 1 verification PNG (autoreg.png — `[registry] 10 apps registered`
  in boot log)
- `autoreg_calc_relaunched.png` — confirms launcher uses registered
  geometry

## Pickup list

- ~~**Phase 1 (apps self-register)**~~ ✓ Done.
- **Phase 2 (generalize registry to other kinds)**: rows tagged
  with `kind` (APP/KEY/THEME/etc.). Same module holds them all.
- **Phase 3 (keymap as registry rows)**: migrate the keystroke
  dispatch to read from registry kind=KEY.
- **`shell_get_program` API** to let kernel/winedit read names
  from registry memory (currently stored but not displayed)
- **Migrate winedit's `app_label`** to use registry once names
  readable from C
- **`host_persist BLOCK backend`** — still queued, the actual
  upcoming goal
- **EMMC validation on real Pi** — hardware
- **Help text expansion** — cosmetic
