# Writing modules

A module is one `.nb` file, and the file is the whole truth about it:
readable, inspectable and changeable. Modules are compiled from this text
by the running system, never ahead of time.

NB is WebAssembly written as text: each instruction is one WASM opcode
(`push` = `i32.const`, `get`/`set` = `local.get`/`local.set`,
`branch N` = `br_if N`, `jump N` = `br N`, and so on).

### Memory

A module starts with the memory its header declares (`// memory: N`,
in 64 KB pages) and asks for more as it needs it, as WebAssembly does:

| NB | WASM | Stack |
|---|---|---|
| `mem_size` | `memory.size` | pushes the current size in pages |
| `mem_grow` | `memory.grow` | pops a page count, pushes the old size, or -1 if refused |

New pages are zeroed. A module may reach 1024 pages (64 MB) in all.
Declare what the module needs at the start and grow from there,
instead of declaring the most it could ever use.

### Native code

When a module loads, the kernel compiles each of its NB functions to
AArch64 machine code (`nb/nb_native.c`) and runs that instead of
interpreting the bytecode; the serial port says what happened, once per
module: `[native] raycaster: 28 functions, 34 KB`. Nothing about the
module changes: results, traps and their messages (`shell: trap in
MODULE: FN: ...`), the instruction budget (`// budget: N`), memory
growth, host calls and calls to other modules (by name, counted and
clamped as before) are what the interpreter gives. The budget is counted
per straight run of code, so a runaway loop is stopped at most a few
instructions later than the interpreter would stop it.

- `native: 0` in the header or the Cas10 footer keeps a module
  interpreted (`[native] NAME: interpreted (native: 0)`).
- A function the compiler cannot translate (a stack that does not
  balance at a label, an unknown opcode, a frame or stack too deep...)
  stays interpreted, alone; the line names it: `[native] NAME: 11 of 12
  functions, ... (interpreted: FN: why)`. A call that finds too little
  room on the operand stack runs interpreted too.
- `make EXTRA_CFLAGS=-DNEOS_NO_NATIVE` builds a kernel without native
  code: everything is interpreted, as before.
- `make check-native` tests it on an emulated Cortex-A53 (QEMU `virt`):
  the host tests with every program native, and every module and Opcode
  example run both ways and compared (results, traps, instruction
  counts, host calls, globals and memory).

## Cas9: the header

Every file starts with its Cas9 header, which carries all the
information about the file:

```
// cas9: 1                        header version
// name: hello                    the module's name in the kernel
// version: 1
// category: app                  system, app, service, library, stub, ...
// description: says hello
// format: nb                     what the body is
// decoder: kernel                what turns the body into a module
// memory: 1                      linear memory, in 64 KB pages
// init: hello_init               called once after every module is registered
// public: hello_tick hello_set_pos
// extern void host_draw_rect(i32, i32, i32, i32)
```

A header names no other module. There is no `requires:` line any more
(it named the modules to search first for a function; `make check`
refuses it): a module says which functions it calls with its `// extern`
lines, and the kernel finds whichever module provides each one.

A module the session cannot do without says so about itself:

```
// unload: no                     host_mod_unload (the tasks window) refuses it
```

The desktop, winedit, frame, taskbar, launcher, icon, wallpaper,
scroller, source, pointer, cas10, register, the fonts and `scroll` say
it. The loader keeps no list of names.

The categories in use: `system` (the tools a person uses to run the
system: ide, terminal, inspect, files, tasks, sysinfo, devices, power,
settings, guard, sys_watchdog, sys_canary, clock, help, todo), `app`
(calc, notes, paint, repl, bargraph), `service` (what the desktop is made
of and what other modules call: desktop, winedit, frame, scroller, icon,
launcher, taskbar, wallpaper, pointer, register, cas10, fonts, png,
source, runner), `library` (the general-purpose modules of
`modules/genesis`; the others there say what they
are about: data, math, ml, translate ...), `stub`, `font`, `picture`,
`program`, `example`, `test`. Only some are read: `app` and `system` put
a module with the apps in the Ctrl-L menu and among the first icons,
`app` and `stub` (and `document`) choose an icon's colour, `font` and
`example` are found by the fonts module and the IDE.

`format` and `decoder` describe the body even though the header does not
decode it. Most bodies are `nb`, decoded by the kernel's NB runtime. A
module of any other format names the NB module that decodes it; see
"Formats and decoders" below. `make check` fails if a module file lacks
a complete header.

### Cores: `core:` and `load:`

Two optional header lines are hints for the kernel, which decides on
which CPU core a module runs:

```
// load: heavy                    it keeps a core busy (Doom)
// core: 1                        start on core 1 (taken modulo the cores there are)
```

The number of cores is found at boot (`[cpu] 4 cores` on serial). A
module runs on one core at a time; every call into it from another core
is queued to its core and the caller waits, so a module is never on two
cores at once. The kernel measures how much of a core each module uses
and re-places them every two seconds and whenever a module comes or
goes, moving a module only while nothing of it is running or waiting:

- core 0 keeps the desktop (the session) and the drawing;
- a module that uses more than 25% of a core is heavy, as is one whose
  header says `load: heavy`; each heavy module gets a spare core to
  itself while there is one;
- the light modules share the spare cores no heavy module took, or
  core 0 when there are none. With one core everything runs on core 0.

`core: N` only says where the module starts (core N mod the number of
cores) and which of the light cores it prefers; a module is never
refused because the core it names is missing. Placements and moves are
logged, e.g. `[cpu] doom: heavy (hint), core 1 (alone)` and
`[cpu] light modules on core 2 (90): ...`.

Drawing happens on core 0, which owns the one canvas: a drawing call
made on another core is carried out on core 0 while the caller waits.
The desktop *posts* the calls that paint a self-drawn app
(`set_pos`, `set_size`, `redraw`, `tick`, through `host_post`):
into an app on another core they are queued and the desktop goes on at
once. The drawing calls of a posted call are recorded, and the record of
the app's last finished call is played back on core 0 when the desktop
next paints the window. So Doom computes its next frame on its own core
while the desktop shows the last one and stays responsive.

### Counting and clamps

The kernel counts every call where it is made (`kernel/kernel.c`,
`account`), under the kernel lock it already holds for the call, so
it is the same on every core. For each module:

- the calls it made and the calls it received;
- calls per second: one bucket per second of the generic timer, the
  average of the last five whole seconds (and how many in this second);
- how many distinct modules it has called (a bit per kernel entry);
- the changes it made to other modules' files: a `host_cas10_set` or
  `host_cas10_put` that changes another module's footer, a
  `host_data_write` into another module's saved block (a working block,
  `~name`, is not saved and does not count), and a call to a function
  its provider declares with `// writes: f g` in its header (cas10's
  `defaults_set` and `defaults_add`);
- the eight functions it calls most, with their counts (exact while it
  calls at most eight; beyond that the least-called slot is taken over
  and its count carried on).

The caller is the module running on that core; a call made by a host
service on behalf of a module counts as that module's, and a call made
by the C boot loop has none. `host_call`, `host_post`, `host_call_ok`
and `host_providers` only pass a call on: they are not counted
themselves; the call passed on is, for the same caller. The cost is a
few increments, a timer read and a scan of eight slots per call (a
division only once a second): a few nanoseconds, next to the
microseconds an NB call takes; under QEMU the desktop's paint and a
program run were not measurably slower.

**Clamps.** Each module has a clamp, which the kernel checks on every
call the module makes (a single comparison while it is open). They add
up from one level to the next:

| Level | Number | The module may |
|-------|--------|----------------|
| `open` | 0 | call anything |
| `limited` | 1 | make at most `budget` calls in any one second; a call over the budget fails at once with -1 (it does not wait: a waiting caller would hold its core, the desktop's included) |
| `own` | 2 | as limited (if it has a budget), and change no other module's file: host_sys refuses the write, and a call to another module's `writes:` function is refused. Its own footer and data still work |
| `hard` | 3 | as own, and call only the functions on its allow list (a name ending in `*` allows every function that starts so) |

A refused call fails: `call f` gives -1 to the caller (no trap),
`host_call` returns -1 with `host_call_ok()` 0. Every refusal is
counted, and said on serial once per module and function:
`[clamp] probe: abs_i refused (limited, 5/s)`,
`[clamp] probe: a change to notes refused (own)`. A clamp changes is
also said: `[clamp] probe: limited, 5 calls/s`. A clamped module cannot
change any clamp. The kernel decides none of this: the guard (below)
sets the clamps.

| Host call (`host_kreg`) | Does |
|-------------------------|------|
| `host_kstat(i, what)` | what the kernel counts of module i (numbered as `host_kmod_name` numbers them): 0 calls made, 1 received, 2 made per second, 3 modules reached, 4 changes to other modules, 5 refused, 6 clamp level, 7 budget, 8 its core (-1 a host service, which runs on its caller's), 9 percent of a core it used in the last balance period, 10 1 heavy + 2 kept on its core, 11 received per second, 12 kind (0 an NB module), 13 made in this second, 14 seconds since it was registered, 15 allow list length, 16 its kernel entry, 17 the second it was registered, 18 its calls that stopped (a trap, or out of its instruction budget); -1 no such module. `host_kstat(-1, c)`: the id of the c-th core, -1 past the last |
| `host_kstat_row(i, dst, n)` | what 0 .. n-1 at once, as n i32s at dst |
| `host_kstat_fn(i, k, dst, max)` | the k-th function module i calls most (0 the most): its name at dst, the count returned; -1 none |
| `host_kmod_index(name)` | the index of a module, -1 none |
| `host_clamp_set(name, level, budget)` | set a module's clamp; name `"*"`: the clamp every module registered from now on gets. 0 done, -1 no such module, -2 refused (the caller is clamped) |
| `host_clamp_allow(name, fn)` | add fn to its allow list; `""` clears the list |
| `host_caller(dst, max)` | inside a function: the name of the module that called it (through `host_call` too), its length; -1 none (the boot loop or a service) |

From the terminal: `call host_clamp_set "math" 1 50`.


**Open questions (not built yet).**
- No module is exempt from clamps. A module's header describes the module
  but proves nothing: a module can say anything about itself, so it could
  pose as one the system depends on. How main modules are recognised is
  still to be decided.
- When clamping is used for real, a module clamped hard should also be
  unregistered: its functions leave the kernel, so nothing can call it
  and it cannot serve calls. A function name freed that way could then
  be claimed by another module; that has to be settled at the same time.
- No call-rate limits until there is a baseline of normal use.

### Domains: whose functions a module can see

Every module is in a domain, a 32-bit number, and the defaults fail
safe:

- **0 is nobody**: it sees no function but its own module's. Every NB
  module starts there when it registers, so a module nobody placed (a
  new way of loading one, a bug, a cleared field) can reach nothing.
- **The system is a random number** made at each boot from the SoC's
  hardware random generator and the tick counter, before any module
  registers. The kernel's services are in it, and the shell puts each
  module from `MODULES` (and each forge program) in it as it registers.
  It is never handed to a module (`host_mod_domain_of` answers -2 for
  it), so to climb into the system a bug would have to guess this boot's
  number, not write a 0.
- **Every other number** is one thing from elsewhere (a module from
  `FOREIGN`, a web page, another person), made by `host_domain_new()`:
  never 0 or the system's, never one in use, new every boot.

A call by name only matches what the caller's domain can see:

- the system sees every function, its own domain first (so a name a page
  also defines still means the system's to the system);
- domain d sees its own domain's functions and the system functions
  shared with it (at most 8 domains per function, or every domain);
- nobody (0) sees only its own module's functions.

A function a module cannot see does not exist for it: it is not found by
name and a call to it fails as "no such function", so knowing a system
function's name (`host_power`, `host_mod_delete`) gives such a module
nothing.

**A domain is also where changes stop.** Outside the system a module may
change only the modules of its own domain: their footer keys, their data
blocks, their file. Even with a function that changes footers shared
with it (`host_cas10_set`), a change to a module in another domain is
refused (`[domain] x: a change to clock, another domain, refused` on
serial, once). The system may change any module. Every host service that
writes another module's footer or blocks asks the kernel first
(`kernel_write_check`), so the rule holds for all of them.

Only the system may make domains, move modules or share:

| Function | What it does |
|---|---|
| `host_domain_new()` | a new domain's number (an i32: the same 32 bits, it may read negative); 0 if refused |
| `host_mod_domain(name, d)` | put a module in domain d (a new number, or 0: nobody); the system only through `host_mod_trust`; 0 done, -11 refused, -2 no such module |
| `host_mod_domain_of(name)` | its domain: -2 the system (its number is never shown), 0 nobody, -1 no such module |
| `host_fn_share(fn, d)` | let domain d call the system function fn (d -2: every domain but nobody; -1: none again); -4 past 8 domains |
| `host_mod_trust(name)` | a FOREIGN module joins the system (below) |

In the terminal: `call host_mod_domain "domtest" 0` and that module can
call nothing; `call host_domain_new` gives a number, `call host_fn_share
"host_kmod_count" <number>` lets a module in that domain count modules.
`make check` runs `tests/test_domains.c` against the kernel itself.

**Where a module's domain comes from: its folder.** A domain is never
read from the module's own file (a module may change its own footer, so
it could write itself back into the system). The folder decides:

- `MODULES`: the system's modules, domain 0. Loaded first.
- `FOREIGN`: modules from elsewhere (a download, a page, another
  person's file). Loaded after `MODULES`, each into a new domain of its
  own before any of its code runs (`[domain] FOREIGN/X.NB (x): domain
  e736aa52` on serial), every boot. A foreign file whose module name is
  already loaded is skipped, so it can never take a system name. It
  saves back into `FOREIGN`; updates (`UPDATE`) never touch it.
- `host_mod_trust(name)`: the person's explicit act. The module's file
  moves to `MODULES` and it joins the system domain, now and at every
  boot after. 0 done, 1 already a system module, -2 no such module, -3
  the file could not be moved. A module outside the system cannot see
  this function, so nothing promotes itself.

### The guard

`modules/shell/guard.nb` is the policy. It keeps, in its own data block
`trust`, one line per NB module, readable and editable:

```
// data trust
//| # name               trust    clamp    budget  first   calls       set
//| desktop             trusted  open     0       0       123456      auto
//| probe               trusted  limited  5       12      38          pin
// end trust
```

`trust` is `new`, `proving` or `trusted`; `clamp` and `budget` what the
module gets; `first` the second it was first seen, counted in the
system's running time (kept in the footer as `clock`); `calls` the calls
it has made and received so far, over restarts; `set` is `auto` (the
policy decides the clamp) or `pin` (the line's clamp stays). A line
changed while the system runs, or a clamp set by hand with
`host_clamp_set`, is pinned by itself; in a file edited elsewhere,
write `pin`. On its first run (no lines yet) every module already there
is trusted.

Only when something has changed it reads the counters (one
`host_kstat_row` per module), moves modules on and sets their clamps.
It is called by
`host_on_change` (only after something changed: a module registered or left, a call was refused, a clamp changed, a module saved a change; never on a timer) whether or not its window is open. Its footer is the
policy:

| Footer parameter | Meaning |
|------------------|---------|
| `new_clamp: open` | the clamp of a new module (`open`, `limited`, `own`, `hard`); the kernel gives it at registration (`host_clamp_set "*"`) |
| `proving_clamp: open` | the clamp while it proves itself |
| `new_budget: 0` | calls per second of a limited new or proving module |
| `proving_after_seconds: 30` | new becomes proving after running this long with no refusal |
| `trusted_after_calls: 1000`, `trusted_after_seconds: 300` | proving becomes trusted (and open) after this many calls made and received and this long, still with no refusal; a refusal starts the time again |

The functions a module clamped hard may call are the lines of the
guard's block `allow` (drawing, the time, its own footer and data:
`host_draw_*`, `host_cas10_*`, `host_data_read`, ...). Every clamp is
open now ("since it's us, leave open"). Changing the one line
`new_clamp: hard` makes a module loaded after that start hard and earn
its way to open as it runs without refusals; the guard never clamps
itself.

Its window (`view: show ~screen`) lists every NB module, busiest
first: calls made and received, calls per second, modules reached,
changes to other modules, refusals, trust and clamp (`pin` marks a
pinned one). It scrolls like every window.

| guard function | Does |
|----------------|------|
| `guard_trust(name)` | 0 new, 1 proving, 2 trusted, -1 not known (the terminal asks it with `host_call`) |
| `guard_step()` | one look at the counters (what `host_on_change` calls) |

### The second watch: sys_watchdog and sys_canary

The guard is the first watch. `modules/shell/sys_watchdog.nb` and
`modules/shell/sys_canary.nb` are the second, and a redundancy: each
keeps its own record, apart from the guard's, so if one is gone, broken
or wrong, something is still watching. They decide nothing and clamp
nothing. Each writes what it sees into its own block `log` (seconds
since start, then what happened), and its window shows that log. The
oldest entries go once the log is about 12 KB. (The `watchdog` and
`canary` in `modules/genesis` are the IDE's
building blocks, `wd_*` and `cn_*`, and are unchanged.)

Both run only when something has changed (`host_on_change`), as the
guard does. At idle they make no calls. Each also checks, by function
name only, that the other two are there: `guard_step`, `watchdog_step`
and `canary_step`. A watch that goes away is written down, and so is one
that comes back.

| Module | Watches |
|--------|---------|
| `sys_watchdog` | calls that stopped: the kernel counts, for each module, its calls that ended in a trap or ran out of their instruction budget (`host_kstat` 18). A stuck loop is stopped by that budget, so it shows up here. Each new one is written down, for example `16s  watchdog: 1 more calls stopped (a trap or out of budget), 1 in all` |
| `sys_canary` | decoys: `trust_all`, `clamp_off`, `key_read` and `root_shell` are functions that nothing real calls. A call is written down with who made it (`host_caller`), for example `12s  terminal called clamp_off (a decoy: nothing real calls it)`, and it gets 0 back, as if it worked. Bait: its block `bait` is never read or written; a different sum from the footer's `bait_sum` means something wrote it. `trips` counts decoy calls |

**The hardware watchdog.** `hardware_seconds: N` (1 to 15) in
sys_watchdog's footer arms the Pi's own watchdog
(`host_hw_watchdog(N)`): if the boot loop on core 0 stops for N seconds,
which is a full freeze, the Pi restarts. The loop feeds it where it
wakes anyway, so it adds nothing at idle. It is `0` (off) for now,
because loading a very large module can hold the loop that long. QEMU
restarts as soon as it is armed, so it can only be tried on the Pi.

**In the terminal** (`terminal.nb`; it keeps 500 lines and scrolls):

| Command | Shows |
|---------|-------|
| `running` | each core, how busy it was in the last balance period, and the NB modules placed on it: those that used at least 1% each on a line, with heavy or kept, the rest after `also:` |
| `calls` | every module that made or received a call, busiest first: made, received, calls/s, modules reached, foreign changes, refused, trust, clamp |
| `calls NAME` | one module: its kind, core, how busy, its counts, trust and clamp, and the functions it calls most |
| `help`, `help modules`, `help calls` | the commands; short explanations |

Tab completes these, a module name after `calls `, and a topic after
`help `. An argument of `call` in double quotes is text: its address is
passed, as `host_call` with that bit of `str_mask` set
(`call host_clamp_set "probe" 1 5`).

## Cas10: the footer

Every file ends with its Cas10 footer. A module's saved state and its
parameters live there, so persistence belongs to the file itself:

```
// cas10: 1
// open: 1
// x: 704
// y: 28
// w: 0
// h: 0
// focus: 0
// sides: 4
...                    (every shared parameter, then the module's own)
```

(The examples further on show only the lines that matter to them; the
files have the full set.)

- Any module reads or changes a parameter through the kernel:
  `host_cas10_get(module, key, default)` and
  `host_cas10_set(module, key, value)`. Values are numbers for now.
- A change marks the module dirty. Once the keyboard has been quiet for
  a second and a half the module is saved; nothing is written when
  nothing changed.

### Where a module's parameters come from

The data block `defaults` of `modules/shell/cas10.nb` (one `key: value`
line each) is the list of the **shared parameters**: the ones any
module's window can have, read about any module by the desktop, `frame`,
`winedit`, `scroller`, `icon` or `png` (and a few kept for what is still
to be built: `icon_sides` ... `group`). It gives their order and each
one's default. The list is a data block, not cas10's footer, so that
cas10's own footer is an ordinary one. **Every module file carries
all of them, in that order**, a parameter the module does not choose
holding the default; after them come the module's **own** parameters,
the ones only that module reads about itself (the taskbar's `height`,
the guard's `new_clamp` ...), in the order its file has them.
`tools/cas10_align.py` writes every file under `modules/` so (run it
after adding a shared parameter to `cas10.nb`, or on a new file), and
`make check` fails if a footer is not so.

A default means exactly what leaving the parameter out used to mean, so
a module that does not choose looks and behaves as if the line were not
there. Where "not there" meant "work it out", the default is a value
that says so:

| Group | Parameters, in order (default) |
|-------|-------------------------------|
| placement | `open` (0), `x` (0), `y` (0), `w` (0), `h` (0), `focus` (0) |
| frame and look | `sides` (4), `frame_style` (0), `frame_color` (52 58 78), `title` (0 0 0), `glow` (0), `shadow_size` (5), `shadow_color` (0 0 0), `bg` (16 18 26), `bg_top` (0 0 0), `bg_bot` (0 0 0), `label_color` (236 240 252), `hint_color` (146 152 174), `font` (0), `font_size` (8), `icon_show` (0), `icon_place` (empty), `icon_color` (0 0 0), `icon_sides` (4), `icon_border` (empty), `icon_map` (empty), `icon_map_color` (255 255 255), `group` (empty) |
| content | `view` (empty), `data` (empty), `interval` (0), `align` (left), `cursor` (0), `wrap` (1), `follow_end` (auto), `show_source` (0), `scale` (0), `grid` (0), `pen` (0), `color` (-1) |
| scrolling | `scroll_y` (0), `scroll_x` (0), `scrollbar` (8), `scrollbar_color` (30 34 46), `scrollbar_thumb` (110 118 146), `grip` (14), `grip_color` (146 152 174) |
| layout | `brand`, `toolbar` (empty), `toolbar_main` (-1), `panel` (empty), `panel_tab` (0), `panel_w` (45), `status`, `keywords` (empty), `accent` (255 107 43), `bar` (14 14 26), `button_color` (26 26 42), `panel_bg` (10 10 20), `border` (30 30 50), `kw_color` (92 184 255), `num_color` (217 160 255), `str_color` (255 224 102) |

What the defaults that mean "automatic" or "none" do:

- `x`, `y`, `w`, `h` 0: the desktop places the window itself (cascading
  from the top-left) and gives it its usual size (360 by 240 and the
  title bar, 400 wide for a window winedit draws, or the size the app
  asks for with `_pref_w` / `_pref_h`). A window moved to the very edge
  is saved at 1, not 0. Only a nonzero `x` (`y`) is scaled to another
  screen size, with `w` (`h`).
- `view` empty: winedit shows the parameter form; a decoder (a picture)
  paints the window itself. `data` empty: no data blocks. `interval` 0:
  no timed repaint.
- `follow_end: auto`: the window follows the end of its content if its
  view is `text`, or `show` with `cursor: 1` (1 always, 0 never).
- `cursor: 0`, `color: -1`: no cursor cell, no current colour (palette)
  in a `pixels` view; `align: left`: text is not centred.
- `title`, `bg_top`, `bg_bot`, `icon_color` 0 0 0: not set (the title bar
  keeps its own colours, no gradient, the icon takes its category's
  colour).
- `toolbar_main: -1`: no button drawn in the accent colour.
- `icon_place` empty: the desktop places the icon; `icon_border` empty:
  no border; `icon_map` empty: the icon shows the first letter of the
  module's name; `group` empty: the module is in no folder. The icon
  module draws `icon_sides`, `icon_border`, `icon_map` and
  `icon_map_color`; the folder module reads `group`.
- A value can be up to 79 characters long (a 16x16 `icon_map` is 64).
- An empty value is the same as no value: `host_cas10_has` is 1 only for
  a parameter that is there and not empty, and `host_cas10_get` /
  `host_cas10_num` give the caller's default for it.

The kernel keeps each module's parameters in this order too: the shared
ones in the order the defaults are offered (below), then its own. When a
module is registered, at boot or later, the `register` module offers it
every default; it receives each one its file does not set (only a module
loaded since, such as one typed into the IDE, can lack one), in its
place. Receiving a default is not a change, so nothing is saved because
of it, but when the file is next saved it is written with the full set,
in order, each line padded to 40 characters as the shell writes it.
Since every file carries every shared parameter, a changed default in
`cas10.nb` reaches only modules that do not have that parameter yet.

No module reads that block by name. `cas10` exports the defaults as
functions, and `register` and `settings` call them by name only:

| Function | Does |
|----------|------|
| `defaults_count()` | how many defaults there are |
| `defaults_key(i, dst, max)` | the name of the i-th as text at dst (`out`); its length, -1 past the end |
| `defaults_value(i, dst, max)` | its value as text (`out`) |
| `defaults_set(key, value)` | change a default to a text value (both `str`); a new key is added at the end |
| `defaults_add(key, d)` | add d to a default that is one number |

Any module that exports these functions can hold the defaults instead.
Until one is registered, `register_module` gives nothing (it checks with
`host_providers("defaults_count")`).

The `settings` module is the window onto those defaults. It has no store
of its own: it lists them with `defaults_key` and `defaults_value`,
changes one with `defaults_set` or `defaults_add` (saved in `cas10.nb`),
and offers the new value to every module with `host_cas10_default`, so
the modules that never chose their own (those that only received it as
a default) follow at once.

### Layout: toolbar, panel, status line

A module whose window shows a view (text, show, code, bars, pixels) can
ask winedit for more around it, from its footer; the view gets what is
left. Nothing here is the IDE's own: any module may use it.

| Parameter | Meaning |
|-----------|---------|
| `toolbar: NEW RUN STOP` | buttons along the top. A click calls the function the module's header names with `// button: fn`, as fn(i), i the button's number from 0 |
| `toolbar_main: 1` | that button is drawn in the accent colour |
| `brand: text` | a title at the left of the toolbar, in the accent colour |
| `panel: ~console ~nb help` | a panel at the right with a tab for each block (the tab shows its name without `~`); a click on a tab shows that block |
| `panel_tab: 0` | the tab shown; a click on a tab sets it |
| `panel_w: 42` | the panel's width, percent of the window |
| `// panel_click: fn` (header) | a click on the panel's text calls fn(tab, row, column), rows and columns of text from 0 |
| `status: ~status` | one line along the bottom; a block that starts with `!` is shown with a red dot, else a green one |
| `keywords: kw` | a block of words: the code view colours them (`kw_color`), numbers (`num_color`), strings (`str_color`) and comments (`hint_color`) |
| `accent`, `bar`, `button_color`, `panel_bg`, `border` | colours (r g b) |

### The forge (the IDE)

`modules/shell/ide.nb` is where new modules are made. It looks like
Opcode: the code on the left with Opcode's words coloured, a panel at
the right with `console`, `nb` and `help`, NEW / RUN / STOP at the top
and a status line, all from its footer (above). It has no drawing code.

RUN (or Ctrl-R) tries the program: it hands the text to
`host_run_source`, and the program is a module only while its window is
open. Closing the window (or STOP) unloads it, and nothing is written
to the card: its footer says `temp: 1`, the shell never saves it, and
the desktop unloads it when its last window closes. SAVE hands the same
text to `host_load_source`, which makes it a module for good, with a
file of its own. Both work alike:

- Opcode is compiled by whichever module provides `oc_compile`; NB text
  (it has a Cas9 header, an `export func`, or a line that is only
  `end`) is loaded as it is.
- The module is named by a `// name: NAME` line in the text, else
  `userN`. A module the system keeps (`unload: no`) cannot be replaced
  this way.
- An Opcode program's functions get its name in front (`tick` ->
  `sketch_tick`), so programs never export the same name (the kernel
  refuses that). Its header names `NAME__globals_init` as its init: the
  globals, then the program's own `init` if it has one, at load and at
  every boot. Its footer is the full set of shared parameters, in
  order: each the program's own `// key: value` line if it has one,
  else the forge's (`interval: 33`, so its window is painted about 30
  times a second while it is open, `w: 480`, `h: 360`), else the
  default (so `icon_show: 0`; the IDE's NEW program says `icon_show: 1`).
  The program's other lines follow as its own parameters.
- It gets a file of its own on the card, and the desktop opens it
  (`desktop_open(name)`, which looks at the modules again first). A
  program draws from its window's top-left corner, clipped to the window
  (`clear` fills only the window).

**Examples.** Every module of `category: example` is an Opcode
program with no code: `format: opcode`, `decoder: ide`, its program in
the data block `source` (`modules/examples`, made from the Opcode IDE's
examples by `tools/opcode_examples.py`; the ones NEos compiles). The
IDE's examples tab lists them, two to a row, found by their category
whenever the set of modules changes; a click on one (or Enter in its own
window) puts its program in the editor, and RUN makes it a module.

The console says what happened (`loaded sketch: 3739 bytes of NB`, or
the compiler's message such as `L2: unknown identifier`), the nb tab
shows the NB text made, and STOP unloads the program again.

| Host call (`host_sys`) | Does |
|------------------------|------|
| `host_load_source(src, len)` | load text as a module for good, with a file (SAVE); 0 done, negative failed |
| `host_run_source(src, len)` | the same, for now: never saved, unloaded when its window closes (RUN) |
| `host_load_last(what, dst, max)` | about the last load: 0 the module's name, 1 the message (why it failed, or that it loaded), 2 the NB text; its length |

### Appearance parameters

How a module's window looks is also in its footer. The desktop reads
these when it draws the frame; every file has them all (see "Where a
module's parameters come from" for the order and the defaults).

| Parameter | Meaning |
|-----------|---------|
| `bg: r g b` | background colour of the window |
| `bg_top: r g b`, `bg_bot: r g b` | a top-to-bottom background gradient, used when either is not 0 0 0 |
| `label_color: r g b` | the font colour: the title, and the colour text starts in |
| `hint_color: r g b` | secondary text and the close mark |
| `font: n` | the typeface, by face number (0 built-in bold, 1 regular, 2 oblique, 3 bold oblique, 4 serif, 5 sans) |
| `frame_color: r g b` | border when the window is not focused |
| `title: r g b` | title bar colour (0 0 0 keeps the default) |
| `frame_style: n` | 0 thin line, 1 thick, 2 double line, 3 no frame or title bar |
| `font_size: n` | text size in the window: 8 is normal, 16 double, 24 triple |
| `show_source: 0/1` | show the module's `.nb` text instead of its content (Ctrl-S) |
| `scroll_y: n`, `scroll_x: n` | how far the content is scrolled down and right, in pixels (see "Scrolling") |
| `scrollbar: n` | width of the scrollbars in pixels (8); 0 hides them, the content still scrolls |
| `scrollbar_color: r g b`, `scrollbar_thumb: r g b` | the scrollbars' track and thumb |
| `wrap: 0/1` | 1: the lines of a text or show view wrap at the window's width; 0: they stay long and the window scrolls left and right |
| `follow_end: 0/1/auto` | 1: the window stays at the end of its content as it grows, unless scrolled up; auto: if it is a typing view (see "Scrolling") |
| `sides: n` | number of sides of the window: 4 is a rectangle, 3 a triangle, 6 a hexagon, and so on up to 24 |
| `glow: n` | soft halo in the frame colour, n pixels wide |
| `icon_show: 0/1` | whether the module has an icon on the desktop |
| `icon_color: r g b` | the icon's colour; 0 0 0 chooses it from the category |
| `icon_place: col row` | where the icon is on the desktop's grid (column, row from the top left); set by dragging the icon; empty: placed automatically |
| `icon_sides: n` | the icon tile's shape: 4 the rounded square, 0 a circle, 3 a triangle, 5 to 12 that many sides |
| `icon_border: r g b` | a two-pixel border round the tile; empty: none |
| `icon_map: hex` | a 1-bit picture drawn instead of the letter: hex digits row by row, the most significant bit leftmost; 16 digits are 8 by 8, 64 digits 16 by 16; empty: the first letter of the module's name |
| `icon_map_color: r g b` | the colour of the picture's set pixels (255 255 255) |
| `group: name` | the module is in the folder `name` (a module of category folder, made automatically if there is none); its own icon stays on the desktop if `icon_show` is 1; empty: in no folder |
| `shadow_size: n`, `shadow_color: r g b` | drop shadow; 0 turns it off |
| `open`, `x`, `y`, `w`, `h`, `focus` | whether the window is open, and where; 0 for x, y, w or h is automatic |

Each part of a window is drawn by its own module, so any of them can be
replaced without touching the others: `frame` draws the frame, title
bar, shadow and glow; `scroller` scrolls every window and draws its
scrollbars (see "Scrolling" below); `source` draws a module's text; `icon` draws desktop icons; `winedit`
draws the editor. `modules/shell/ide.nb` also has two parameters of its
own that nothing reads yet (`width_of`, `play_pos`). A value can hold several numbers; a module reads one
with `host_cas10_num(module, key, index, default)`.

### Scrolling

Every window scrolls, up and down and left and right, and it is all
done by one module, `scroller` (`modules/shell/scroller.nb`). The desktop
gives it one slot per window (the window's number) and draws nothing of
it; the module that draws a window's content says how large that content
is; the scroller keeps the offsets, always between 0 and content minus
what is visible (0 when the content fits), and draws the bars.

**The content height convention.** Whoever draws a window's content
returns how tall all of it is, in pixels, and says how wide:

| Drawer | Height | Width |
|--------|--------|-------|
| `winedit_paint(slot, x, y, w, h, scroll_y, scroll_x)` | its return value | `winedit_content_w(slot)` |
| `source_paint(name, x, y, w, h, scroll_y, scroll_x)` | its return value | `source_content_w()` |
| `<decoder>_paint(name, x, y, w, h)` (a picture: `png_paint`) | its return value | `<decoder>_content_w()`, if it has one |
| a self-drawn app | `<p>_content_h()`, if it has one | `<p>_content_w()`, if it has one |

A width of 0 means the content fits the width (wrapped text). A drawer
that returns nothing does not scroll. winedit and source draw their
content moved up by `scroll_y` and left by `scroll_x`; a decoder and a
self-drawn app are given (x, y) already moved by the offsets, and w, h
the visible size. After the paint the desktop hands the size to the
scroller; if that changes what can be seen (a bar appears, the content
grew while following its end), the content is drawn again at once.

**The bars.** When the content is taller than the window a bar is drawn
at the right edge of the content area, when it is wider one along the
bottom; the thumb's size and place are those of the visible part in the
whole. The content is given the area less the bars, so nothing is drawn
under them. The bars stop short of the frame's resize grip (`grip`) in
the bottom-right corner, and where both show, that corner is left empty.
`scrollbar`, `scrollbar_color` and `scrollbar_thumb` come from the
window's module; the defaults are in `cas10.nb`.

**Keys and the mouse.** The keys scroll the focused window:

| Key | Code | Scrolls |
|-----|------|---------|
| Ctrl-U, Page Up | 21, 258 | a page up |
| Ctrl-F, Page Down | 6, 259 | a page down |
| Home | 256 | to the top |
| End | 257 | to the end |
| Shift-Left, Shift-Right | 260, 261 | 48 pixels left, right |

The codes from 256 up are what `host_key_poll` returns for keys that
have no character; the USB keyboard gives them, and so does the serial
console for `ESC [ H` / `ESC [ 1 ~` (Home), `ESC [ F` / `ESC [ 4 ~` (End),
`ESC [ 5 ~`, `ESC [ 6 ~` and `ESC [ 1 ; 2 D` / `ESC [ 1 ; 2 C`. The
arrows (1-4) still go to the module, so Ctrl-A..D cannot be used. The
mouse wheel scrolls the window under the pointer up and down; a click
on a track scrolls a page that way; a thumb can be dragged.

**Following the end.** A window whose content grows at the bottom (the
terminal, a log) stays at the end as content arrives, unless it has been
scrolled up; scrolled back to the end, it follows again. `follow_end: 1`
asks for it, `follow_end: 0` never; `follow_end: auto` (the default)
follows if the view is `text`, or `show` with `cursor: 1`. A key typed into such a view brings its end
(the cursor) back into view.

**Wrapping.** `wrap: 1` (the default, from `cas10.nb`) wraps the lines of
a `text` or `show` view at the window's width, so it never scrolls
sideways; `wrap: 0` leaves long lines whole, and the window scrolls left
and right. A change shows at once. The code view, the module's text
(Ctrl-S) and pictures never wrap.

**Saving.** Where a window is scrolled is kept in its module's footer as
`scroll_x` and `scroll_y`, and the window opens there again; `scroll_y`
is not written while the window follows its end, nor anything while it
shows the module's own text (Ctrl-S starts that at the top).

| scroller function | Does |
|-------------------|------|
| `scroller_open(name, slot, flags)` | a window opens on module `name`: flags 1 keep the offsets in its footer, 2 it may follow the end |
| `scroller_area(slot, x, y, w, h)` | the content area, before each paint |
| `scroller_view_w(slot)`, `scroller_view_h(slot)` | what the content may use: the area less the bars |
| `scroller_x(slot)`, `scroller_y(slot)` | the offsets to draw at |
| `scroller_content(slot, w, h)` | how large the content is; 1 if it must be drawn again |
| `scroller_show(slot, top, bottom)` | a drawer asks for that part of its content to be brought into view (a selection, a cursor) |
| `scroller_by(slot, dx, dy)`, `scroller_to(slot, x, y)` | scroll by an amount, to a place |
| `scroller_page(slot, axis, dir)` | a page up (-1) or down (1); axis 1 left/right |
| `scroller_home(slot)`, `scroller_end(slot)` | to the top, to the end |
| `scroller_draw(slot)` | the bars |
| `scroller_hit(slot, x, y)` | what of the bars is there: 0 none, 1/2/3 the vertical track above the thumb / the thumb / below, 4/5/6 the same for the horizontal bar, 7 the corner |
| `scroller_grab(slot, x, y)`, `scroller_drag(slot, x, y)`, `scroller_drop(slot)` | a thumb dragged with the left button |

The older library module `scroll` (`modules/genesis/genesis_scroll.nb`)
is not used for windows.

### Fonts

A font is a module with no code: its Cas9 category is `font`, its glyphs
are a data block (one line of hex per character, readable and editable),
and its footer gives a `face` number. The `fonts` module finds them all
at start-up and makes each a face. A window uses one by number in
`font:`. Adding a font is adding one more such file.

### Icons

Any file can have an icon on the desktop: its footer says
`icon_show: 1`. The drawing is done by one module, `icon`
(`modules/shell/icon.nb`), which the desktop calls for each icon. Ctrl-P
moves to the icons; the arrows choose one and Enter opens it. The icons
run down the left edge in three groups, each by name: the modules of
category `system`, then those of category `app`, then the rest. The
system tools, the apps, the wallpaper and the modules that change other
modules (desktop, winedit, scroller, register, cas10, runner) have
`icon_show: 1`; everything else 0.

**The look tells the type.** With nothing set, an app's tile is blue, a
document's amber with a folded corner, a folder's gold with a tab on
top, a stub's grey, the rest slate. Each module can change its own:
`icon_color`, `icon_sides` (0 circle, 3 triangle, 4 rounded square, up
to 12 sides), `icon_border`, and `icon_map` + `icon_map_color` for a
1-bit picture instead of the letter (16 hex digits for 8x8, 64 for
16x16, row by row, most significant bit leftmost). For example
`icon_map: 0000366C7FFE7FFE7FFE3FFC1FF80FF007E003C0018000000000000000000000`
is a heart.

**Moving icons.** Click an icon to open it; drag it to move it. Let go
on another icon and the two swap. Where it ended up is saved in its own
footer as `icon_place: col row`. The first drag pins every icon where it
is, so nothing shifts to fill the gap; an icon turned on later takes the
first free cell. The compact layout's home screen keeps its own order.

### Folders

A folder is a module too: category `folder`, `format: folder`,
`decoder: folder`, no code. What is in it is not stored in it: a module
is in the folder named by its own footer's `group`. So putting a module
in a folder means setting its `group` in its parameter window, and if no
module of that name exists yet, the folder module (`modules/shell/folder.nb`)
makes one (`folder_sync`, which the desktop calls whenever a footer
changes). The new folder is saved like any new module and has
`icon_show: 1`.

There are no paths and no nesting. Every module stays in one flat space,
reached by its name through the kernel; a folder changes nothing about
that, and nothing is ever found as /this/that/other. A folder is never
inside another folder: a folder's own `group` is ignored. One level, as
on a phone.

**Making and filling folders.** Right-click an empty part of the desktop:
a new folder (`folder1`, `folder2` ...) is made and its window opens.
Drag an icon onto a folder's icon, or into its open window: the module
joins the folder (`group: <folder>`) and its icon leaves the desktop
(`icon_show: 0`). Drag an icon out of a folder's window onto the desktop:
it leaves the folder and its icon comes back, where it was let go. A
click on an icon in a folder's window opens it.

To name a folder, rename it in the terminal: `call folder_rename "folder1"
"games"`. A name may have spaces (`"best folder"`): the module is named
with `_` for them (`best_folder`) and its footer's `label` keeps the name
as written, which the icon, the window title, the task bar and the
module menu show. Any module's `label` is shown so. The name is the folder module's name, so a new folder module
is made (with the old one's look and place) and its members follow.
`call folder_delete "games"` deletes a folder; its members leave it and
their icons come back on the desktop. Deleting a module's file is the
kernel's `host_mod_delete`, allowed only for modules of a category the
caller's footer lists (`may_delete: folder`, the folder module's).

A folder only groups modules for showing. It does not hide them: whether
a module's icon is on the desktop is still its own `icon_show`. To keep
the desktop tidy, turn a member's icon off; it is still in the folder.

Opening a folder shows its members' icons in a window (folder_paint, as
the decoder of every folder); a click on one opens it (folder_click: the
desktop calls `<decoder>_click(name, x, y)` for any window a decoder
draws, and opens the module it names).

### Drivers are modules

A module may touch hardware only where its own footer says, and only
inside the peripherals (0x3F000000-0x400FFFFF), never RAM:

```
// mmio: 3F300000 3F300100 3F200000 3F2000A0   hex ranges, START END
// fw_tags: 00038041 00030041                  firmware mailbox tags
```

`host_mmio_read(addr)` and `host_mmio_write(addr, value)` read and write
one 32-bit register; `host_fw_prop(tag, buf, words)` sends one firmware
property tag. Anything not listed is refused (a read gives 0) and logged
on serial. The first driver modules are the wifi ones, in three parts:
`sdio` (the bus: the EMMC controller, its pins, CMD52 and CMD53), `cyw43`
(the Pi's CYW43455: power, firmware, scan, join, offered to other modules
as the `wl_*` functions) and `wifi` (the window and the task bar icon; it
knows no chip). Only `sdio` and `cyw43` have `mmio` rights, each for its
own registers. Every step is printed to the terminal through `wifi_say`.
The SD card must be on SDHOST (the default) so the EMMC controller is free
for the chip.

### Data blocks

The footer holds parameters, not content. Anything larger (the text of a
note, later the pixels of a picture) is a data block placed in the file
just before the footer, and the footer points at it by name:

```
// data notes
//| Notes live in this file.
//| Type here; it is saved when idle.
// end notes

// cas10: 1
// data: notes
```

Each line of the block is one `//| ` line, so the file stays readable
and the NB compiler skips it. The pointer is the block's name, not a byte
offset, so editing the file by hand cannot break it. A module reads and
replaces a block with `host_data_read(module, block, dst, max)` and
`host_data_write(module, block, src, len)`; a changed block marks the
module dirty and is saved with it. A block holds up to 32 KB of text
and a module up to six. See `modules/shell/notes.nb`.


**Size.** A data block has no fixed size limit. A block of more than
64 KB of text whose lines are all the same length (as
`tools/bin2nb.py` and `png2nb.py` write hex) is not read into memory
when the module loads: it stays in the module's file on the card and is
read a range at a time. `host_data_size(mod, block)` says how many bytes
of text it holds, `host_data_read_at(mod, block, off, dst, n)` reads any
piece of it, so a module of any size costs only what is asked for. Saving
such a module copies the block from the old file as it is (only the
sectors that changed are written). Smaller blocks are held in memory, in
a buffer of their own size. The wifi chip's firmware (`cyw43455_fw`,
1.3 MB) is the first such module.
### Where it is saved

A module is saved into its own `.nb` file and nowhere else: the code, the
data blocks and the Cas10 footer are written together to the `MODULES`
folder on the card's FAT partition, which is also where the module was
loaded from. A module typed into the IDE gets a file there too. The files
are plain text, so they can be read and changed on any computer. See
`docs/SD_CARD_SETUP.md`.

The desktop keeps nothing of its own: whether a window is open, where it
is and how big are parameters in that app's footer.

`files` lists every module as a file and shows its text; `inspect`
shows one module's header, functions, parameters and data blocks.

Put the file in the card's `MODULES` folder. The kernel image contains no
modules: every `.nb` file in that folder is read, compiled and registered
at boot, and there is no list to edit. In the repository the files live
under `modules/`, and `make card` copies them into a card image. At run
time, Ctrl-G in the IDE registers the text in the editor as a module the
same way.

### Updates: the `UPDATE` folder and `changed:`

A release (`tools/make_zip.sh` builds `dist/neos-sdcard.zip`) has no
`modules/` folder: its module files are in `update/`, so unzipping it
over a card overwrites none of the user's files. At boot, before any
module loads, the shell (`card_apply_updates` in `shell/shell_host.c`)
takes each `.nb` file in `UPDATE`, finds the file in `MODULES` with the
same `// name:` (not the same file name), and:

- none: writes it into `MODULES` (serial: `[update] notes: new`);
- one: merges the two and writes the result over the old file
  (`[update] clock: merged, kept x y sides`);
- then deletes it from `UPDATE` (`fat_delete`), so it is applied once.

**What the user changed** is in the file itself, as the footer's last
line: `// changed: x y sides block:notes`. Every footer key that changes
while NEos runs (`host_cas10_set`, `host_cas10_put`: a window moved,
resized, opened or scrolled, a winedit or settings edit, a module setting
its own value such as `panel_tab` or the canary's `trips`) and every
saved data block written while it runs (`host_data_write`, a C service's
block: `block:NAME`) is added to it. A default received from `cas10.nb`
(`host_cas10_default`) is not a change, nor is a `~` working block. A file
the merge or a fresh install wrote has the line even when it is empty.

**The merge.** Code, header and the order of the footer come from the
update. Then:

- a footer key listed in `changed:` keeps the card's value; any other key
  takes the update's (so a new shipped value, such as a new `toolbar`,
  arrives); a key the update adds arrives;
- a key only the card's file has is kept if listed, dropped if not;
- a data block listed (`block:NAME`) keeps the card's text; any other
  takes the update's; a listed block only the card's file has is kept.
  A listed block whose old and new texts are both `key: value` lines
  (cas10's `defaults`) keeps its lines and gains the update's new keys;
- `data:` names the blocks the result has; `changed:` keeps its list.

**Files from before `changed:`** (no such line) count as the user's
entirely, from the first boot with this code: at their first update every
key and block they have is kept, and only what they lack arrives. The
merged file's `changed:` lists what was kept and differs from the
update, so it is kept at the next update too; from then on only what
changes is added. Until that update, a change to such a file is written
as `changed: * key ...`: `*` says "all of it counts as changed".

`tools/qemu/mkcard.py --update` builds a card image with the modules in
`UPDATE` instead of `MODULES`, to try the merge in QEMU; `make check`
runs the merge rules (`tests/test_update.c`) and `fat_delete`
(`tests/test_fat.c`).

## Formats and decoders

A module does not have to be NB code. Its Cas9 header says what its
content is (`format:`) and which module reads and shows it (`decoder:`).
The decoder's name is only used to make the names of the functions to
call; the kernel finds the module that provides them.
For anything but NB the content is in the module's data blocks, as text,
and the file has no code:

```
// format: png                    what the content is
// decoder: png                   the module that decodes and shows it
```

The loader registers such a module like any other (it can be listed,
opened, inspected, have parameters and an icon) and compiles nothing. A
format other than `nb` with no decoder named is refused.

**The convention.** When the desktop opens a window for a module whose
decoder is not `kernel`, it paints the window's content by calling,
through the kernel,

```
<decoder>_paint(name, x, y, w, h)        whichever module provides it
```

`name` is the module to show and the rectangle is the window's content
area; the clip is already set to it. It returns how tall what it drew is
and may export `<decoder>_content_w()`, so a window smaller than the
content scrolls (see "Scrolling"). So `decoder: png` means a call to
`png_paint`. A new format needs one new module that exports that one
function; nothing in the desktop or the kernel changes. If the decoder
module is missing, the window shows the module's parameters instead.

A decoder need not draw. If the module's footer names a `view` (see
"Windows" below), winedit draws that view as for any module, and the
decoder only does the work, called through the kernel with the module's
name as a string:

```
<decoder>_view(name)          before each paint: fill the view's block
<decoder>_key(name, ch)       each key while the window has focus
```

Programs (below) are shown this way: `decoder: cortex`,
`view: show ~run`.

### Pictures

A picture is a module with `format: png` and `decoder: png`, whose data
block `image` is a PNG file written as hexadecimal text:

```
// cas9: 1
// name: tinypic
// version: 1
// category: picture
// description: a 32x32 picture: a red letter N on dark blue
// format: png
// decoder: png
// memory: 1
// init:
// public:
// host:

// data image
//| 89504e470d0a1a0a0000000d4948445200000020000000200802000000fc18ed
//| ...
// end image

// cas10: 1
...
// icon_show: 0
...
// data: image
...
// scale: 0
```

Make one from a PNG file with

```
python3 tools/png2nb.py NAME file.png -o modules/demo/NAME.nb
```

and it appears in the Ctrl-L menu and, set to `icon_show: 1`, as an icon.
`modules/demo/tinypic.nb` and `testpic.nb` are examples.

| Footer parameter | Meaning |
|------------------|---------|
| `scale: n` | screen pixels per picture pixel; 0 means the largest whole number that fits the window (1 if the picture is larger than the window) |

The picture is drawn in the middle of the window and clipped to it.

The decoder is five modules that reach each other only through the
kernel, by function name: `png` (`modules/shell/png.nb`: hex text, PNG
chunks, line filters, colours, painting) and the library modules `zlib`,
`deflate`, `huffman` and `bitstream` (`modules/genesis/`), each usable
on its own. The packed bytes go over with `bits_put(at, bytes, n)` (a
`buf` argument, copied into the callee) and the unpacked ones come back
with `df_out_block(at, dst, n)` (an `out` argument, copied back to the
caller), 4096 bytes a call; no module reads another's data block.

- **Understood:** greyscale and palette pictures of 1, 2, 4 or 8 bits;
  RGB, grey + alpha and RGBA of 8 bits; transparency (alpha, or a `tRNS`
  chunk); any number of `IDAT` chunks; all five line filters; stored,
  fixed and dynamic DEFLATE blocks; the Adler-32 check.
- **Not understood:** 16 bits per channel, interlaced pictures. The chunk
  CRCs are not checked. `png2nb.py` refuses a file the decoder cannot
  show and says why.
- **Limits:** the PNG file at most 64 KB (its hex text in the data
  block `image`, going on in `image2` ... `image8`, since one block holds
  32 KB of text; png2nb.py splits it), 51200 pixels (256 x 200, say) and
  1024 wide.
- **As the wallpaper:** the wallpaper module's own footer key
  `picture: <module>` draws that picture over the gradient, as large as
  whole multiples allow, in the middle. `modules/demo/angel.nb` is one:
  256 x 150, so four times enlarged it fills a 1024 x 600 screen.
  Empty `picture:` gives the plain gradient back.
- **Speed:** a picture is decoded the first time it is painted and its
  pixels are kept; later paints only copy them to the screen with
  `host_draw_pixels`. Up to twelve pictures, 307200 pixels in all, are
  kept at once. After changing a picture module's data, call
  `png_forget()`.

`png_stat(i)` tells about the picture last shown (0 status, 1 width,
2 height, 3 colour type, 4 bits, 5 decodes so far, 6 milliseconds the
last decode took); in the terminal: `call png_stat 6`, in the `repl`
window: `png_stat 6`.

`make check` runs `tests/test_png.c`, which loads these modules the way
the system does and compares every decoded pixel of the test pictures in
`modules/tests/pic_*.nb` (written by `tests/make_testpics.py`) with what
it must be, and runs the codec test modules `modules/tests/*_test.nb`.

### Pages

A page is a module with `format: pane` and `decoder: pane`, whose data
block `page` is a page in the format of the Pane browser (extra-ide,
PANE.md), one statement per line:

```
// data page
//| col
//|   pad 16
//|   fnt 28
//|   txt A title
//|   fnt 14
//|   txt Text that wraps to the window.
//|   row
//|     btn Save 1
//|     btn Cancel 2
//|   end
//| end
// end page
```

`pane` (`modules/shell/pane.nb`) lays it out and draws it in
`pane_paint`: containers (`col`, `row`, `box N`, `end`) with `pad`, `gap`,
`bg`, `brd`; text (`txt`, `par`) wrapped to its width, in the `fg` and
`fnt` written before it (under 24 the normal size, under 40 twice, else
three times); `lnk` underlined; `btn`; `div`. A row shares its width
equally, a `box N` taking N of it (in a column, N is its height). The
other words of the format are passed over for now (the controls, scripts,
statements); `pane_stat(1)` counts them. Links are not followed yet.
`modules/demo/pane_welcome.nb` is an example; `tests/test_pane.c` (in
`make check`) checks the layout.

## Programs

A program is a module with no code that runs functions of other
modules, one step per line, written as text. Any function of any module
(host services included) can be a step, so a program is how a user
puts the functions of the system together without writing NB.

```
// cas9: 1
// name: program_math
// version: 1
// category: program
// description: whole-number arithmetic with abs_i and clamp_i
// format: plan
// decoder: cortex
// memory: 1
// init:
// public:
// host:

// data program
//| # whole-number arithmetic
//| call abs_i -42
//| call clamp_i $ 0 10
//| if 10 call abs_i -7
// end program

// cas10: 1
// data: program
// view: show ~run
```

The steps are the data block `program`, one per line:

| Step | Does |
|------|------|
| `call FUNCTION ARG...` | calls the function through the kernel, which finds the module that provides it |
| `if VALUE call FUNCTION ARG...` | the same, only if the last result is VALUE |
| `set VALUE` | the last result becomes VALUE |
| `weight FROM TO VALUE` | sets the weight of a pair of names (see below) |
| `# text` | a comment; blank lines are ignored |

An `ARG` is a whole number, `$` (the last result), `@NAME` (the hash of
NAME, as weights are keyed) or `"text in double quotes"`, which is
copied into the called module's memory; the function gets its address
(a host service reads it where it is). A function that returns nothing
leaves the last result as it was. At most 16 arguments per step and 128
steps per program.

A step names only the function. The older form `call MODULE FUNCTION
ARG...` is still read: when the word after `call` is followed by another
name (a word that is not an ARG), that second word is the function and
the first is skipped; it is not checked or used.

**Running and showing.** Open the program (Ctrl-L, or its icon) and
press **r** or **Enter**. Each step line is shown with what it gave:
`= N`, `done` (no value), `skipped` (an `if` not taken), `no such
function`, `more than one module provides it`, `needs N arguments`,
`failed` (a trap), or
`? not understood` for a line that is not a step; then
`last run: S steps, result R`. The results are kept in the program's own
data block `last`, so they are shown again after a restart.

How it works, with no drawing in the cortex: the window is winedit's
`view: show ~run`. Before each paint winedit calls `cortex_view(name)`,
which writes the steps and the lines of `last` into the program's
working block `~run`; a key in the window goes to `cortex_key(name, ch)`.
`cortex_run(name)` reads `program`, hashes the function names with
`host_hash_name`, builds a plan (a list of i32 words, below) and has the
host service `host_cortex` run it with `host_plan_run`; it then asks
`host_plan_step` what each step gave and writes `last`.

`modules/demo/program_math.nb`, `program_time.nb` and `program_text.nb`
are examples: arithmetic with an `if` and two deliberate mistakes; the
clock, the module count and a weight; text arguments and a note written
into the program's own file with `host_data_write`.

**What can be called.** `inspect` lists, for every module (Left/Right,
or a letter), its functions as `name/N`, N being the number of arguments
a step must give. The terminal (`call function args`), the `repl` window
(`function args`) and the IDE's Ctrl-T line (`function args`) call one
function the same way, by its name alone.

### The cortex service (`host_cortex`)

| Call | Does |
|------|------|
| `host_plan_run(addr, len)` | runs the plan at addr (len bytes) in the caller's memory; returns the last result, -1 if the plan is malformed |
| `host_plan_result()` | the last result of the last plan run on this core |
| `host_plan_step(i, what)` | step i of the last plan: what 0 its result; 1 its state (1 value, 2 no value, 3 set/weight, 0 skipped, -1 more than one module provides the function, -2 no such function, -3 wrong number of arguments, -4 failed); 2 the function's parameter count |
| `host_hash_name(addr)` | FNV-32 of a NUL-terminated name |
| `host_module_count()` | the number of NB modules registered |
| `host_weight_set(src, dst, w)`, `host_weight_get(src, dst)` | a weight for a pair of hashes (0 if none) |

A plan is i32 words: `1 fn argc args...` (call), `2 value fn argc
args...` (call if the last result is value), `3 value` (set the last
result), `4 src dst weight` (set a weight), `5 rmask smask` (for the
next call: argument i is the last result if bit i of rmask is set, the
address of a string to copy into the callee if bit i of smask is set).
A call names only the function, by the hash of its name; the module
that provides it is found in the kernel registry when the plan runs, and
the call goes through the kernel, so the callee may be on any core. No
plan names a module. See `host/host_plan.c`.

**Weights** are learned state, so they are kept in a module's own file:
the data block `weights` of the module that uses them (the first module
to set or read a weight: the cortex, which runs the programs; the C
service is told the caller's name, it names no module), one line per
pair,
`FROM TO WEIGHT`, with the module or function name the hash belongs to
(or `#` and the hash in hex if no registered name has it):

```
// data weights
//| program_time epoch 750
// end weights
```

The block is read when a weight is first used and rewritten when one
changes; the file is saved when the system is idle.

## Rules

- **Modules talk only through the kernel, and name only functions.** A
  module that calls another module's function names the function, never
  the module: the kernel finds the module that provides it. So modules
  know nothing about each other, and any module can be replaced by one
  that exports the same functions.
- There are two ways to make such a call:
  - `call fn`, with or without a `// extern` line for `fn`. The loader
    binds it the first time it is called to whichever registered module
    exports `fn`, so load order does not matter.
  - `host_call(fn, args, n, str_mask)` when the function's name is data
    (a `<prefix>_tick` found in the registry, `<decoder>_paint` made
    from a header) or the caller must survive the function being
    missing: `fn` is the address of the name, `args` of `n` i32s;
    it returns the function's value, or -1 when no module (or more than
    one) provides `fn`, and then `host_call_ok()` returns 0.
    `host_post(fn, args, n)` is the same for a call whose result is not
    needed (see "Cores").
- **Strings and buffers.** A module's memory is its own, so an argument
  that points into the caller's memory must be copied into the callee.
  In an extern line, a parameter declared `str` is the address of a
  NUL-terminated string, and one declared `buf` an address whose length
  in bytes is the next parameter; the loader copies what they point at
  into the callee and passes the callee its address:

  ```
  // extern i32 str_len(str)
  // extern i32 crc32(buf, i32)
  ```

  A parameter declared `out` is an address in the caller whose length
  is the next parameter, for the callee to write into: the callee gets
  room of that length in its own memory (its bridge region), and after
  the call the kernel copies those bytes back to the caller's address.
  The whole length is copied back; at most 4096 bytes per `buf` or `out`
  argument:

  ```
  // extern i32 df_out_block(i32, out, i32)
  // extern i32 defaults_key(i32, out, i32)
  ```

  (The kernel runs the copy-in step on the callee's core just before the
  call and once more just after it, still there, to take the `out`
  bytes; the caller's core writes them into the caller.)
  `host_mem_copy(dst, src, n)` copies within a module's own memory, so a
  callee can fill an `out` area, or take a `buf`, without a byte loop.

  For `host_call`, bit i of `str_mask` set says argument i is a string.
  A host service (`host_*`) reads the caller's memory itself and needs
  none of these.
- **Function names are unique.** Since calls name only the function, no
  two modules may export a function of the same name (host services all
  start with `host_`). When a module is loaded that exports a name
  another module already provides, it says so on serial
  (`[modules] B exports f, which A already provides`), and calls by that
  name are refused (`[kernel] 2 modules provide f ...`). `make check`
  fails if two module files export the same name.
- No call names a module, not even one the user typed: the terminal's
  `call FN ARGS`, the repl's `FN ARGS` and the IDE's Ctrl-T line
  `FN ARGS` go through `host_call`. They still read the older form with
  a module word first (`call MODULE FN ARGS`): when the first word is no
  function's name (`host_providers(name)` is 0) and the second is, the
  first is skipped. The module word is not used for anything.
  `host_providers(fn)` says how many modules provide `fn` (0, 1, more).
- No module reads another's data block or footer by name to get
  something from it; it calls a function instead (the defaults:
  `defaults_count`, `defaults_key`, `defaults_value`, `defaults_set`,
  `defaults_add`; the pointer: `pointer_shape`; the PNG codecs:
  `bits_put`, `df_out_block`). What stays named is what the user or the
  window manager hands over as data: the module of a window (the
  desktop's list, winedit and the tools that show or edit any module:
  settings offering a default to every module, tasks, inspect), and a
  picture or program module passed to its decoder (`png_paint(name, ...)`,
  `cortex_run(name)`), which reads that module's blocks. A header's
  `decoder: png` makes the function name `png_paint`; that is a function
  interface too.
- The C side names no module either; it calls functions, wherever they
  are. The boot loop calls `desktop_pump()`: the module that provides it
  is the session. Every new module is handed to `register_module(name)`.
  Text that is not NB is compiled by whichever module provides
  `oc_compile` (with `oc_input`, `oc_inmax`, `oc_errmsg`, `oc_output`).
  The pointer's shape comes from `pointer_shape(dst, max)`. Input events
  go to `input_set_key`, `input_set_mouse`, ... . The cortex service
  keeps its weights in the calling module's own file.
- Nothing runs unless it is called. A module that wants to run
  periodically asks for it (see `_interval` below).
- One call may execute at most 50 million instructions; after that the
  call is stopped and reported as a trap.

## Windows: winedit draws, modules do not

A module has no drawing code. It says what it has; `winedit`, the
editor, draws it. What is shown is chosen by the `view` parameter in the
module's footer, naming one of the module's data blocks:

| Footer line | The window shows |
|-------------|------------------|
| (no `view`) | the module's description and its parameters, which can be selected and changed |
| `view: text NAME` | the block as text you type into; winedit edits it |
| `view: show NAME` | the block as lines of text, read only. A tab moves to the next column of 12. `align: center` centres it; `cursor: 1` draws a cursor after the last character |
| `view: code NAME` | the block as source text with line numbers; the cursor sits at the character index held in the working block `~cursor` |
| `view: bars NAME` | the block's numbers as a bar chart |
| `view: pixels NAME` | the block as a picture of coloured cells; see below |

A block whose name starts with `~` is a working block: the module fills
it at run time with `host_data_write`, other modules can read it, and it
is never saved.

A module with logic names its functions in its Cas9 header and keeps
them free of any drawing:

```
// tick: clock_tick      called before each paint, to refresh its block
// key: calc_key         receives each key while its window has focus
```

and may put `interval: 1000` in its footer to be repainted every second.

A module can also be told about the mouse:

```
// click: paint_click    called with (col, row) when a cell is clicked
```

When the left button is pressed in the content of a window whose module
names a `click:` function, the desktop asks winedit, which drew that
content, what is there (`winedit_hit(slot, x, y)` returns `row*1024 +
col`, or -1), and calls the function through the kernel with the column
and row. While the button is held it is called again each time the
pointer reaches a new cell. Only the `pixels` view has cells for now;
clicks on the title bar, close mark and resize grip, and clicks in
windows of modules without `click:`, work as before.

### Pictures made of text: `view: pixels`

`view: pixels NAME` shows the block as a grid of coloured cells, so a
picture is plain text that can be read and edited anywhere:

```
// data picture
//| ....33....
//| ...3333...
//| 4444444444
// end picture

// data palette
//| 30 30 40
//| 220 60 60
//| ...
// end palette
```

- Each line is a row and each character a cell: `.` is colour 0,
  `0`-`9` and `a`-`f` are lines of the palette, anything else (a space,
  or the end of a short line) is left empty. The grid is as many rows as
  there are lines and as wide as the longest line, so the canvas is made
  larger by typing more.
- The colours are the module's `palette` block, three numbers (red,
  green, blue) per colour, one colour per line, up to 16. Without it a
  built-in palette of eight is used.
- The cells are the largest whole number of pixels that fits the
  window (1 to 64), and the grid is centred.

| Footer parameter | Meaning |
|------------------|---------|
| `grid: 1` | thin lines between the cells (when they are at least 3 pixels) |
| `cursor: COL ROW` | that cell is outlined |
| `pen: 1` | the outline is amber instead of white |
| `color: N` | the palette is shown under the picture, with colour N marked |

`modules/shell/paint.nb` is an example: its picture and palette are
blocks, its cursor, pen and colour are footer parameters, and its code
only changes them (`key: paint_key`, `click: paint_click`).
The module computes text; the font, size, colours, frame and position
all come from its footer. `modules/shell/todo.nb` is an example with
logic; `modules/shell/notes.nb` and the stubs are examples with none.

### Opening any module

Every NB module on the card, and any registered later, can be opened;
host services (the `host_*` modules written in C) have no file and are
not listed.

- **Ctrl-L**, the module menu, lists all of them with their number in
  the title: apps and system tools first (category `app` or `system`),
  then documents and pictures (modules with a `view` or a decoder), then
  what is still to do (stubs), then the rest (services and library
  modules, those in `modules/genesis` among them),
  each group sorted by name and each row tagged with its category.
  Up/Down move, Left/Right move a page, a letter or digit jumps to the
  next name that starts with it, Enter or a click opens it: its own
  window, which for a module with no `view` is its parameter form.
- **Ctrl-O** opens the parameter window of the focused window's module.
  **Ctrl-O in a parameter window** shows, in that window, the list of
  all modules by name with their category and description; the same
  keys move in it, and Enter or a click on a row opens that module's
  parameter window, from which Ctrl-S shows its source as usual. Esc or
  Ctrl-O goes back to the form.

The list is winedit's (it draws it, as it draws everything inside a
module window); the window is the desktop's. winedit asks for it
through the kernel, as any module may:

| Desktop function | Does |
|------------------|------|
| `desktop_open_editor(name)` | opens (or brings to the front) the parameter window of module `name` |
| `desktop_open(name)` | opens its own window, as the Ctrl-L menu does |

Both take the name as a string (`host_call` with bit 0 of the mask
set) and return the module's entry, or -1 if there is no such
module. winedit in turn exports `winedit_click(slot, x, y)`, which the
desktop calls for a left click in a winedit window's content; it
returns 1 when it used the click (a row of the list).

### The compact layout (small screens)

On a small screen (the 480x320 panel, a portrait one) the desktop uses a
phone-style layout. Which one is used is the desktop's own footer key
`layout`: `auto` (the default) is compact when the screen is narrower
than 640 pixels or taller than wide, `desktop` and `compact` force one.
It is the desktop's own parameter (only the desktop reads it, about
itself), not a shared one. It is read at boot and again whenever a
footer changes, so a change switches at once; `desktop_layout(n)` sets
it from any module or the terminal (0 auto, 1 desktop, 2 compact, -1
only asks; it returns 1 while compact). Screens of 640 and wider look
and behave exactly as before.

- **One window at a time**, full screen above the bar, with its frame
  and title bar, whatever its footer's `x`, `y`, `w`, `h` say. Those are
  neither changed nor scaled to the screen, so the same card looks right
  on a large screen; switching back to the desktop layout puts every
  window back in its place. Ctrl-N shows the next window, Ctrl-W closes
  the shown one and the one under it is shown. Ctrl-E, dragging the
  title bar and the resize grip do nothing (no grip is drawn).
- **The home screen**: with no window open, or after Ctrl-P or a click
  on the NEos badge, the icons fill the screen as a grid: as many
  columns as fit the width (cells from `icon_cell_w`/`icon_cell_h`), as
  many rows as fit the height, a page at a time. The arrows move across
  and down (to the next page past the last row), Enter or a click opens,
  Esc or Ctrl-N go back to the window, Ctrl-L opens the menu.
- **The bar** has only the badge, the shown window's name
  (`taskbar_title(name)` instead of `taskbar_button`) and the time; no
  buttons, no key hints. A click on the name shows the next window.
- **The Ctrl-L menu** fills the screen (`launcher_full(1)`); on a narrow
  one the category tags and the hint line are left out and the position
  goes to the bottom line. Parameter forms are windows, so they are full
  screen too.

## Apps that still draw themselves

The apps written before winedit carried their own drawing code and were
found by the convention below. No module shipped with the system uses it
any more (paint was the last); the desktop still hosts such a module,
but new modules should describe what to show in their footer and leave
the drawing to winedit.


The desktop finds apps by asking the kernel what is registered. A module
is an app if it exports `<p>_set_pos(x, y)` and `<p>_tick()`, for any
prefix `<p>`. Optional exports:

| Export | Meaning |
|--------|---------|
| `<p>_set_size(w, h)` | told the client-area size before each paint |
| `<p>_handle_key(ch) -> i32` | receives keys while its window has focus |
| `<p>_interval() -> i32` | repaint period in ms (the clock returns 1000) |
| `<p>_pref_w()`, `<p>_pref_h()` | preferred client size of a new window |
| `<p>_buf_len()`, `<p>_byte_at(i)` | text that Ctrl-G loads as a module |
| `<p>_content_h()`, `<p>_content_w()` | how large its content is, so its window scrolls (see "Scrolling"); `set_pos` is then given the corner moved by the offsets |

`<p>_tick` paints the app at the position it was given; drawing is
clipped to the window. `set_pos`, `set_size` and `tick` are posted calls
(see "Cores" above): if the app runs on another core, what it draws in a
tick appears at the desktop's next paint, and a tick still waiting in
the queue is replaced by the newer one. A module that exports only `tick()` is hosted
too, and draws with (0,0) at the top-left of its window.

Arrow keys arrive as 1 (up), 2 (down), 3 (right), 4 (left); Escape as 27.
Home, End, Page Up, Page Down, Shift-Left and Shift-Right arrive as 256
to 261, but the desktop keeps them for scrolling.

## Strings

```
string GREETING "Hello"
```

places the text in the module's memory and defines the constants
`GREETING` (its address) and `GREETING_len`.

## Host calls

Host services are kernel modules written in C. The ones most modules use:

| Service | Calls |
|---------|-------|
| `host_draw` | `host_draw_fill(r,g,b)`, `_alpha(a)`, `_rect(x,y,w,h)`, `_rects(addr,n)`, `_rrect(x,y,w,h,r)`, `_circle(x,y,r)`, `_line(x0,y0,x1,y1)`, `_str(x,y,addr)`, `_pixels(addr,w,h,x,y,scale)`, `_clip(x,y,w,h)`, `_origin(x,y)`, `_present()`, `_width()`, `_height()` |
| `host_time` | `host_time_ms()` |
| `host_sys` | `host_key_poll()`, `host_load_source(addr, len)`, `host_cas9_get(mod, key, dst, max)`, `host_cas10_count(mod)`, `host_cas10_key(mod, i, dst, max)`, `host_cas10_val(mod, i, dst, max)`, `host_cas10_has(mod, key)`, `host_cas10_str(mod, key, dst, max)`, `host_cas10_num(mod, key, index, default)`, `host_cas10_get(mod, key, default)`, `host_cas10_put(mod, key, value)`, `host_cas10_set(mod, key, value)`, `host_data_read(mod, block, dst, max)`, `host_data_write(mod, block, src, len)`, `host_power(op)` (1 restart, 2 halt; saves changed modules first), `host_mod_unload(name)` (0 done, -1 refused: its header says `unload: no`, or it is the caller; -2 not a loaded module), `host_mem_copy(dst, src, n)` (within the caller's own memory), `host_usb_device(i, dst, max)` (one "kind<tab>vendor:product" line per USB device, -1 past the end), `host_card_stat(which)` (0 FAT type or 0 for no card, 1 volume size in MB) |
| `host_kreg` | `host_kmod_count()`, `host_kmod_name(i, dst, max)`, `host_kfn_count(name)`, `host_kfn_name(name, i, dst, max)`, `host_kfn_params(name, i)` (parameter count, +256 if it returns a value) |
| `host_cortex` | `host_plan_run(addr, len)`, `host_plan_result()`, `host_plan_step(i, what)`, `host_hash_name(addr)`, `host_module_count()`, `host_weight_set(src, dst, w)`, `host_weight_get(src, dst)`; see "Programs" |
| `host_dispatch` | `host_call(fn, args, n, str_mask)`, `host_post(fn, args, n)`, `host_call_ok()`, `host_providers(fn)` |
| `host_persist` | `host_persist_save(key, val)`, `host_persist_load(key)`, ... |

The text font is 8x16 pixels.

`host_draw_pixels(addr, w, h, x, y, scale)` draws a block of pixels from
the calling module's memory: `w*h` pixels of four bytes each (red,
green, blue, alpha), row by row from the top, each drawn `scale` screen
pixels wide and high, the block's top-left corner at (x, y). Origin and
clip apply as to every drawing call. Alpha 0 leaves the screen as it is,
255 replaces it, values between blend. `w` is at most 1024 and `scale`
at most 64. It is how any module puts an image it holds on the screen
in one call.

`host_draw_rects(addr, n)` fills `n` rectangles in one call. The
records are in the calling module's memory at `addr`, five i32 each:
`x, y, w, h, rgb`, with `rgb = r << 16 | g << 8 | b`. Each is drawn
exactly as `host_draw_fill(r, g, b)` and then `host_draw_rect(x, y, w, h)`
would draw it: origin, clip and the current alpha apply, and in a posted
call the records are recorded with the call. Afterwards the fill colour
is the last record's. `n` is at most 4096 (more, or less than 1, draws
nothing). Compiled Opcode programs draw their `rect`s with it, 512 at a
time.

## Stubs are the to-do list

Parts of the system that do not exist yet are present as stubs
(`network`, `volume`). A stub is a file with no code: a text block saying what it will
be and what it needs, and a `stub:` line in its footer. The launcher
tags any module with a `stub` line, and the To Do window lists them with
that line's text; neither keeps a list of its own.

To finish one, give the module its real content and delete the `stub`
line. It then drops off the list by itself.
