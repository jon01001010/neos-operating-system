# NEos session — registry module: app metadata as queryable data

Picks up from `SESSION_JOURNAL_wiretest.md`. The user observed —
correctly — that "modules" don't have to be stateful actors with
ticks and inits. A keymap (or registry, or theme, or layout) is a
**data table the kernel queries**. The kernel asks; the module
answers. The bindings move out of C into NB data, where they
belong.

This iteration builds the first such "data module": **`registry`**.
A single source of truth for app_type metadata.

Tarball: **`neos-bm-pi3b-registry.tar.gz`**.

## What ships

New NB module `registry` with the apps table and 8 accessors:

- `reg_init` — seeds the table at boot
- `reg_count -> i32` — total registered apps
- `reg_get_name(app_type) -> ptr` — name string in module memory
- `reg_get_x/y/w/h(app_type) -> i32` — default window geometry
- `reg_get_shortcut(app_type) -> i32` — Ctrl-key char code, 0 if none
- `reg_get_app_type_at(idx) -> i32` — for iteration

10 rows seeded, one per app_type 0..8 + 10 (the gap is 9, intentional).

## Memory layout

Single 1-page (64KB) module. Layout:
- `0..3`: count
- `64..(64 + count*32)`: rows of 32 bytes each
  - `+0..7`: name (NUL-padded)
  - `+8`: app_type (explicit, redundant with row position)
  - `+12,16,20,24`: x, y, w, h
  - `+28`: shortcut char

10 rows × 32 = 320 bytes total. Plenty of headroom for future apps.

## What it replaces — and what it doesn't (yet)

This iteration **uses** the registry from the launcher: when the
user spawns a window, the launcher calls
`registry.reg_get_x/y/w/h(app_type)` to determine where the window
goes, instead of the old hardcoded `(200, 100, 240, 160)`.

Verified end-to-end:
- Close calc (Ctrl-D `c`)
- Launcher Ctrl-L 6
- New calc appears at the registry's stored geometry: x=10, y=75,
  w=300, h=40 (matches the boot-time calc).

INSPECT panel confirms the geometry on the relaunched window,
visible in `registry_calc_relaunched.png`.

The registry **does not yet** replace:
- `winedit`'s `app_label` lookup (still has its own table)
- The kernel's `focus_app[6]` array (could be derived from
  registry.shortcut filtering)
- The keystroke dispatch (could be a keymap module on its own)

Those are subsequent iterations. This iteration's goal was to
establish the pattern: **modules as queryable data tables**, not
stateful actors. The pattern is proven.

## Boot smoke test

To verify the registry, the kernel iterates and prints every entry
at boot:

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

Every reg_get_* accessor returns sensible values for every
registered app_type. shortcut=0x00 means "no Ctrl-key shortcut"
(clock, bargraph, sysinfo).

## Names: a small caveat

`reg_get_name(app_type)` returns a pointer (NB-memory address) to a
NUL-terminated name string. Reading it from C requires
`nb_program_mem_read(prog, addr, buf, max, &n)` which exists in the
nb_interp API — but the kernel needs `shell_t → nb_program*` access
to use it, and that helper isn't exported yet.

For this iteration the names are stored but not surfaced. When we
add `shell_get_program(name) -> nb_program*` (or equivalent) the
launcher can print "[launcher] launched calc at ..." instead of
"[launcher] launched app_type=6 at ..." and winedit's INSPECT
panel can read names from registry instead of its private table.

Filed as a tiny follow-up; doesn't block this iteration.

## Boot status

- `[NEos] 25/25 apps loaded` (was 24/24)
- `mods:25` shown in NEos panel (auto-updated since the count is
  dynamic from `n_apps`)
- No warnings, no failures

## Architectural notes

This iteration's value is **less in the code and more in the
pattern**. Future "data modules" follow the same shape:

- One NB module per coupled-concern cluster
- Init-time seed of the data table
- Read-only accessors (`get_X(key) -> value`)
- Optional setters (e.g. `keymap_rebind(ch, action, arg)`)
- Iteration helper (`get_at(idx)`) for callers that walk all rows

Plausible follow-ups using this pattern:
- **`keymap`** — char → action_id + arg. Kernel asks "what does
  Ctrl-X do?"
- **`appearance`** — color roles, font sizes, chrome dimensions.
  Kernel asks "what color is the focus highlight?"
- **`policy`** — single-instance enforcement, auto-focus on launch,
  z-order rules. Kernel asks "should I block this duplicate?"

Each is small (under 200 LOC), modular, swappable.

## Files in this tarball

- `src/shell_registry.c` — new module (~140 lines NB source +
  C wrapper)
- `src/shell_registry.h` — header
- `kernel_main.c` — apps[] entry, reg_init call, smoke test, and
  launcher uses `reg_get_x/y/w/h`
- `Makefile` — added shell_registry.c to NEOS_SRCS
- `*.before-registry` backups
- 1 verification PNG (registry_calc_relaunched.png)

## Pickup list

- ~~**Registry module**~~ ✓ Done.
- **Add `shell_get_program` API** — small, unblocks reading
  registry names from C, lets winedit/launcher show app names
- **Migrate winedit's `app_label` to use registry** — once names
  readable, drop winedit's private table
- **`keymap` module** — next data module, replaces hardcoded Ctrl-*
  dispatch in kernel
- **`host_persist BLOCK backend`** — still pending; the actual
  goal of the upcoming sequence
- **EMMC validation on real Pi 3B** — hardware
- **Help text expansion** — cosmetic
- Per-instance arc — paused for browser
