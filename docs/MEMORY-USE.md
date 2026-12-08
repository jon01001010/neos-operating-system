# What a module costs in RAM (measured 2026-12-03)

The person's question: "What is the minimum RAM for anything? Then we set
to that and if they need more they ask"; "the amount can't be much more
than file size??"

Measured first, not changed (the sections below the "After" one describe
memory as it was before 2026-12-03: whole 64 KB pages).
The tools: `tools/memuse/` (run.sh, memstatic.c, report.py) and a
measuring build `-DNEOS_MEM_TRACE` (shell/shell_memtrace.h; the watch:
`idf.py -D NEOS_MEM_TRACE=1`). The raw numbers: tools/memuse/results/.

## After: memory held in 4 KB granules (2026-12-03)

Built from this measurement (the person: "mem can grow by 4kb at any
point"; CLAUDE.md "Memory: held in 4 KB granules"): `memory: N` is now
the address space a module may reach; it holds what it touched, rounded
to 4 KB, grown on the first access past it, the strings and the bridge
in a small piece of their own at the top. Measured again with the same
tools and the same tour (raw: tools/memuse/results/watch-granules.txt,
pi-disk-granules.txt; the report has a `held` column now):

| | before | after |
|---|---|---|
| watch QEMU, PSRAM free at ready (no trace build) | 2431 KB | 4200 KB |
| watch QEMU, largest PSRAM block at ready | 1504 KB | 3456 KB |
| watch QEMU, "the modules took" at load | 4627 KB | 2708 KB |
| watch, module memory held at ready (trace build) | 1856 KB (29 pages) | 528 KB |
| watch, module memory held after the tour | 1984 KB (31 pages) | 712 KB |
| watch, RAM held for the modules at ready (report) | 3622 KB | 2365 KB |
| Pi QEMU disk mode, module memory held at boot | 5312 KB (83 pages) | 1548 KB |
| Pi, module memory held after the tour | 7168 KB (112 pages) | 3028 KB |
| Pi, RAM held for the modules at boot (report) | 10751 KB | 7123 KB |
| Pi, heap high mark at boot ("[mem] modules took") | 60949 KB | 58778 KB |
| internal RAM free on the watch at ready | 245 KB | 245 KB |

What still holds the most (the watch after the tour): desktop 364 KB (its
buffers sit up to 340 KB: moving them down is a module change, about
300 KB), winedit 116 KB (a buffer near 115 KB), frame 40 KB, chat 28 KB;
every other module 4-24 KB. The Pi after the tour: browser 776 KB (its
page buffers), png 384 KB (the boot picture's decode, grown with
mem_grow), desktop 384 (its pieces joined: native code that reaches the
strings and bridge often holds what it held before), guard 236, terminal
200, winedit 128 KB. Now the
shell's entry per module (11.3 KB, the fixed footer table) costs more on
the watch (627 KB for 56) than their memory.

How it works (nb/nb_interp.c, nb/nb_native.c, shell/shell_host.c):

- `memory: N` keeps its meaning for modules: N x 64 KB is the address
  space, the most the module may reach; mem_size and mem_grow still count
  64 KB pages (mem_grow adds address space only); FOREIGN modules still
  at most 256 pages, 1024 for all of them. No module file changed.
- Two pieces (nb_interp_priv.h): the low piece from 0, the module's own
  data, grows upward; the high piece holds the string constants (from
  top - 24 KB, as nb_parse.c lays them out) and the bridge, which the
  shell now puts right after the last string (bridge_place), up to the
  top. An access between the pieces, across the line, or above the top
  (pages mem_grow added: translated C's heap) joins them into one low
  piece.
- The check: end <= the low piece's held bytes, the same fast path as
  before (interpreter: one compare; AArch64: add, cmp, b.hi, with x22 now
  that count). The high piece is found inline in the interpreter, and by
  a per-module stub in native code (after the literal pool, no C; each
  access site has a 5-instruction way out to it). Else nb_mem_slow grows
  the block (realloc; no extra the first time, a quarter extra up to
  256 KB when it grows again, so it does not move each granule), with
  every register kept in native code; past the address space it traps
  as before ("load OOB at ..."), with no room "load at ...: out of
  memory". Native code joins a module's pieces once it has reached the
  high piece 8192 times (a bridged buffer read in a loop), so a hot
  module runs as before. Host writes (the bridge, services) grow it the
  same way; zeros written into unheld memory hold nothing; host reads see
  zeros.
- Given back only at quiet moments (no sweeps): a parked module holds
  none (as before); nb_program_mem_trim gives back the extra room and the
  all-zero granules at the end of each piece when a window closes (a
  module that is not parked) and once after the modules start ("[mem]
  NAME gave back N KB" from 16 KB). The bridge starts again at its base
  when no call into the module is under way (as a ring it filled 16 KB
  over time).
- Room: growth never takes the last 256 KB where the port counts memory
  (the watch: shell_mem_room_kb); short of it the idle parked-kind
  modules go back first, else the access traps "out of memory" and
  serial says "[mem] no room to grow a module by N KB". app_wake no
  longer sets the whole declared block aside while a module is built.
- Native code now sits in 4 KB pages of its own: under QEMU a write to a
  page holding translated code throws the translations away, and module
  memory in 4 KB pieces landed next to code (10-25x slower there).
- tests/test_memlazy.c (make check, and as AArch64 code in check-native).

Speed: the interpreter's tests the same (jpeg 1.20 -> 1.19 s, png 0.47 ->
0.46 s, f64 3.60 -> 3.50 s, best of 3, -O2); the AArch64 code's fast
path is the same instructions (add, cmp, b.hi); watch QEMU boot to ready
10.60 -> 10.84 s; the Pi kernel 4.9 KB larger.

## The answer in plain words

1. **The file is not what fills RAM. The 64 KB pages are.** A small
   module awake costs about ten times its file: calc (a 9 KB file) holds
   its text (9 KB), its program (4 KB), its shell entry (11 KB) and one
   64 KB page = about 88 KB. Of that page it wrote 8 KB (4 KB of its own
   data, 4 KB of strings). The desktop (148 KB file) holds 605 KB: 384 KB
   of it is 6 pages, of which it wrote 44 KB.
2. **What is a multiple of the file (code and text copies):**
   - while loading, for a moment: the parser and the bytecode need 4 to 6
     times the file (watch median 6.0 x, Pi 4.2 x; desktop 148 KB -> 903
     KB; js 8.3 MB -> 30 MB). It is freed at once, but on the Pi it sets
     the heap's high mark: the boot log's "[mem] modules took 60 MB" is
     that high mark (sbrk), not what is held (about 11 MB at boot in disk
     mode, measured below).
   - awake: the whole text again (1 x; a parked module keeps only its
     header, median 2.5 KB, and its footer and blocks), the linked
     program (0.2 x the file on the Pi, 0.38 x on the watch's set), the
     Pi's native code (about 0.27 x: 4 MB for the card).
   - always: the shell's entry, 11.3 KB per module whatever the module
     (most of it a fixed table of 96 footer values x 105 bytes): 593 KB
     for the watch's 53, where their footers are 142 KB of text.
3. **What has nothing to do with the file: the data pages.** One page is
   the least today: 64 KB, laid out as own data 0-40 KB, the string
   constants 40-48 KB (8 KB area, most modules use under 1 KB; the most,
   claudeapi, 4 KB) and the bridge 48-64 KB (16 KB where other modules'
   strings and buffers are copied in). Measured: of the modules that wrote
   anything, the median wrote **12 KB in all** (own + strings + bridge;
   watch and Pi alike), own data up to a median 5-6 KB; the bridge saw
   at most 12-16 KB, most modules none (median 0, over 4 KB in 2 of the
   watch's 35 and 6 of the Pi's 89). Many modules never write at all:
   on the Pi with every module loaded, 107 of 196 wrote nothing but
   their strings and still hold 64 KB or more each (stubs, data,
   libraries, fonts; relay holds 24 pages, 1.5 MB, and wrote nothing).
4. **So the true minimum per module today:** parked, about 13-15 KB
   (entry + header + footer + blocks); awake, 64 KB + its text + its
   program, of which a typical module uses 12 KB of the page. In bytes
   the need would be: own data (to its highest address) + its strings +
   a bridge: about 20-25 KB for most modules.
5. **"Start at 1 page, ask for more" works today for most modules**
   (they already ask: mem_grow): on the watch 32 of the 35 that wrote fit
   one page as they are laid out. Those that do not use fixed addresses
   above 40 KB, where a one-page module's strings start (listed below).
6. **Memory in bytes on the watch would save about 1.2-1.4 MB** (of the
   2.3 MB free at ready): at ready 29 pages (1856 KB) are held; what was
   used needs 588 KB as laid out today with a 16 KB bridge, 468 KB with
   the bridge as big as what was passed (at least 4 KB); 168 KB was
   actually written. After the tour (23 modules awake): 1984 KB held,
   799 / 619 KB needed. The desktop alone holds 384 KB and wrote 44 KB,
   but at addresses up to 340 KB: moving its buffers down is ~300 KB of
   that saving by itself. A footer table sized to the footer (not 96
   fixed slots) would save another ~450 KB of entries on the watch.

## Modules that stop "start at 1 page" (fixed addresses above 40 KB)

Measured (they wrote there; pages needed as laid out today):

| module | where | declared | wrote up to | pieces written | note |
|---|---|---|---|---|---|
| desktop | both | 6 | 340 KB | 9-17 x 4 KB | sparse: buffers at fixed places far up |
| winedit | both | 2 | 49 KB | 6-10 | just above 40 KB |
| ide | both | 2 | 59-61 KB | 4-6 | |
| terminal | Pi | 4 | 193 KB | 3 | sparse |
| browser | Pi | 16 | 768 KB | 4 | no page loaded in the tour: a page fills more |
| opcode (the compiler) | Pi | 4 | 213 KB | 7 | the watch: never woke (examples ship compiled) |
| guard | Pi | 4 | 185 KB | 30 | |
| png | Pi | 1 (+5 grown) | 326 KB | 59 | asks with mem_grow: already "ask for more" |
| send | Pi | 3 | 99 KB | 2 | |
| inspect, pane | Pi | 3 | 66-67 KB | 3-4 | |
| example_pong | Pi | 3 | 68 KB | 3 | |
| cortex | Pi | 2 | 64 KB | 3 | |
| js, libm, cjson, cdemo, dstats, exprcalc, hash64, jsonfmt | Pi | 2-18 | 64 KB-1.1 MB | 2-13 | made by the pipeline (c2nb): clang's layout, the C stack ends at 64 KB and the data lies above: at least 2 pages, set by the translator |

Not run far enough here to write, but a `const` above 40 KB says a fixed
address (memstatic's hint): agentdo (135168), claudeapi (96000; plus its
`room` grown at the first message), relay (589824), deflate (229376),
receive (99440: wrote 8 KB in the tour, a buffer far up when a module
arrives), bitstream (65536).

Modules that declare more than they wrote, with no address above 40 KB
(could start at 1 page as they are): every example and face (2 pages,
wrote 4-25 KB), alloc, array, hash and other genesis data
(2), example_nbody (3), text (4).

## How it was measured

- **memstatic** (tools/memuse/memstatic.c): each file through the same
  parser, bytecode emitter and linker the shell uses, every allocation
  counted (mcount.h): parse peak, parsed module, bytecode, load peak,
  the program kept, declared pages, string bytes, the largest `const`
  below the declared memory (a likely fixed address).
- **NEOS_MEM_TRACE** (shell/shell_memtrace.h): memory is handed out
  zeroed, so a 4 KB piece with a byte that is not 0 was written. Each
  module's memory is scanned when it parks, unloads and at each report;
  the pieces of every life of it are kept together. It is a lower bound
  (a 0 written over a 0 is not seen) and needs nothing from the
  interpreter or the native code. The report also gives the text and
  blocks each module holds, its function names and the entry size.
- **The tour**: from the first desktop_pump on (after 20 s, the watch
  40 s), every module that may have a window (not a service, library,
  data, font, math, translator, firmware, input) is opened with
  desktop_open, gets the keys Down Down Up x, and is closed with
  desktop_close, one step every 1.5 s (the watch 4 s), always between
  two pumps; while it runs the session is pumped each step and the
  watch's screen is held on (power_hold). Services are measured through
  their usual callers (the desktop's boot and paints, the windows of the
  tour). Light use: a key and a paint, no web page, no agent message, no
  picture decoded on the watch; a module's heavier paths would write
  more.
- Runs: Pi QEMU (raspi3b, 800x480) with the card's 195 modules in the
  Pi's own disk mode (parking, awake 8) and in ram mode (every module
  loaded: `disk: 0`), and watch QEMU (the 53 of watch_modules.txt from
  the flash, no TF card). make check's harnesses use their own stand-in
  kernels and were not instrumented.

Reproduce: `tools/memuse/run.sh static`, `tools/memuse/run.sh pi`
(disk) or `pi ram`, then `tools/memuse/run.sh report build/run-7.log`;
the watch as tools/memuse/run.sh says.

## Columns

file, ram now, text, blocks, load, prog, native, own_hi, need: KB.
ram now = text + blocks + entry + function names, and while it has pages
its program + native code + pages (not counted: the kernel's
registration, extern stubs, the allocator's own overhead: on the watch
the log says 4038 KB for the 53 at load, this sum 3619 KB). D = declared
pages, max = the most it had, now = pages now (0 parked). touched = 4 KB
pieces written in its own data / the string area / the bridge. need =
own data to own_hi + strings + 16 KB bridge. waste = max x 64 - touched.
1pg: ok = fits one page as laid out today; FIXED = wrote above 40 KB;
hint = wrote nothing here but has a `const` above 40 KB.

## Totals

The watch at ready (before the tour):

Totals (53 modules; 10 wrote data of their own or were passed some; 43 built but wrote nothing past their strings; 20 hold pages now; entry 11456 bytes each):

- files: 1459 KB; text held now: 797 KB; blocks held: 108 KB; entries: 593 KB
- programs of the modules awake now: 261 KB; native code (all compiled): 0 KB
- largest load peak (one module at a time): 903 KB (desktop), 6.1 x its file
- load peak / file size: median 6.0 x, mean 5.7 x
- program kept / file size: 0.38 x (all), text held / file: 0.55 x
- pages held now: 29 (1856 KB); of them touched: 168 KB; needed in bytes (own+strings+16 KB): 588 KB
- the same with the bridge only as big as what was passed into it (at least 4 KB): 468 KB
- RAM held now for the modules (ram now: text + blocks + entry + names, and while awake program + native + pages): 3619 KB for 1459 KB of files (2.5 x)
- pages declared, those that wrote: 1024 KB; touched: 128 KB; needed in bytes: 588 KB
- fit one page as laid out today: 9 of 10 that wrote; FIXED (own data above 40 KB): desktop (340 KB)
- wrote nothing here, a const above 40 KB (likely a fixed address): agentdo (135168), opcode (196608), claudeapi (96000), ide (64100), receive (99440), winedit (117892)
- log: [mem] before the shell: free internal 250 KB, PSRAM 7304 KB, largest PSRAM block 7296 KB
 | [mem] the shell made: free internal 250 KB, PSRAM 6358 KB, largest PSRAM block 6272 KB
 | [mem] they took 4038 KB (free internal 245 KB, PSRAM 2314 KB)
 | [mem] modules loaded: free internal 245 KB, PSRAM 2314 KB, largest PSRAM block 2048 KB

The Pi, disk mode (the default), at boot:

Totals (196 modules; 23 wrote data of their own or were passed some; 173 built but wrote nothing past their strings; 37 hold pages now; entry 11544 bytes each):

- files: 15014 KB; text held now: 1652 KB; blocks held: 375 KB; entries: 2210 KB
- programs of the modules awake now: 370 KB; native code (all compiled): 4040 KB
- largest load peak (one module at a time): 30026 KB (js), 3.6 x its file
- load peak / file size: median 4.2 x, mean 3.5 x
- program kept / file size: 0.20 x (all), text held / file: 0.11 x
- pages held now: 83 (5312 KB); of them touched: 648 KB; needed in bytes (own+strings+16 KB): 1586 KB
- the same with the bridge only as big as what was passed into it (at least 4 KB): 1322 KB
- RAM held now for the modules (ram now: text + blocks + entry + names, and while awake program + native + pages): 10746 KB for 15014 KB of files (0.7 x)
- pages declared, those that wrote: 2688 KB; touched: 604 KB; needed in bytes: 1586 KB
- fit one page as laid out today: 19 of 23 that wrote; FIXED (own data above 40 KB): desktop (340 KB), terminal (192 KB), guard (160 KB), png (311 KB)
- wrote nothing here, a const above 40 KB (likely a fixed address): relay (589824), browser (786432), agentdo (135168), deflate (229376), opcode (196608), claudeapi (96000), inspect (131072), pane (65536), send (131088), bitstream (65536), cortex (98304), ide (64100), receive (99440)
- log: [mem] modules took 60459 KB of RAM (heap 62598 KB used of 384 MB)

The Pi, disk mode, after the tour:

Totals (196 modules; 74 wrote data of their own or were passed some; 122 built but wrote nothing past their strings; 48 hold pages now; entry 11544 bytes each):

- files: 15014 KB; text held now: 11374 KB; blocks held: 1625 KB; entries: 2210 KB
- programs of the modules awake now: 481 KB; native code (all compiled): 4040 KB
- largest load peak (one module at a time): 30026 KB (js), 3.6 x its file
- load peak / file size: median 4.2 x, mean 3.5 x
- program kept / file size: 0.20 x (all), text held / file: 0.76 x
- pages held now: 112 (7168 KB); of them touched: 1020 KB; needed in bytes (own+strings+16 KB): 2945 KB
- the same with the bridge only as big as what was passed into it (at least 4 KB): 2589 KB
- RAM held now for the modules (ram now: text + blocks + entry + names, and while awake program + native + pages): 23925 KB for 15014 KB of files (1.6 x)
- pages declared, those that wrote: 9536 KB; touched: 1380 KB; needed in bytes: 4160 KB
- fit one page as laid out today: 62 of 74 that wrote; FIXED (own data above 40 KB): browser (768 KB), desktop (340 KB), terminal (193 KB), example_pong (68 KB), send (99 KB), inspect (67 KB), pane (66 KB), png (326 KB), guard (185 KB), cortex (64 KB), ide (61 KB), winedit (49 KB)
- wrote nothing here, a const above 40 KB (likely a fixed address): relay (589824), agentdo (135168), deflate (229376), opcode (196608), claudeapi (96000), bitstream (65536), receive (99440)
- log: [mem] modules took 60459 KB of RAM (heap 62598 KB used of 384 MB)

## Tables

### The watch's 53 (watch QEMU, after the tour)

| module | cat | file | ram now | text | blocks | load | prog | native | D | max | now | touched own/str/br | own_hi | need | waste | 1pg |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| desktop | service | 148 | 605 | 148 | 0 | 903 | 62 | - | 6 | 6 | 6 | 36/4/4 | 340.0 | 361.7 | 340 | FIXED |
| agentdo | service | 21 | 14 | 3 | 0 | 147 | 10 | - | 5 | 5 | 0 | no data written | - | - | 316 | hint |
| opcode | library | 130 | 19 | 8 | 0 | 740 | 53 | - | 4 | 4 | 0 | no data written | - | - | 252 | hint |
| claudeapi | service | 65 | 306 | 65 | 7 | 399 | 31 | - | 3 | 3 | 3 | no data written | - | - | 188 | hint |
| example_analog_clock | example | 16 | 13 | 2 | 0 | 96 | 7 | - | 2 | 2 | 0 | 4/0/0 | 4.0 | 24.0 | 124 | ok |
| jpeg | service | 64 | 17 | 6 | 0 | 411 | 25 | - | 2 | 2 | 0 | no data written | - | - | 124 | - |
| example_bouncing | example | 13 | 13 | 2 | 0 | 84 | 6 | - | 2 | 2 | 0 | 8/0/0 | 5.2 | 24.0 | 120 | ok |
| example_lava_lamp | example | 20 | 13 | 2 | 0 | 148 | 9 | - | 2 | 2 | 0 | 8/0/0 | 4.4 | 24.0 | 120 | ok |
| example_matrix_rain | example | 13 | 13 | 2 | 0 | 90 | 7 | - | 2 | 2 | 0 | 8/0/0 | 4.6 | 24.0 | 120 | ok |
| example_snake | example | 20 | 13 | 2 | 0 | 149 | 9 | - | 2 | 2 | 0 | 8/0/0 | 7.2 | 24.0 | 120 | ok |
| example_starfield | example | 14 | 13 | 2 | 0 | 92 | 7 | - | 2 | 2 | 0 | 8/0/0 | 5.8 | 24.0 | 120 | ok |
| face_analog | face | 20 | 14 | 2 | 0 | 116 | 9 | - | 2 | 2 | 0 | 8/0/0 | 4.1 | 24.0 | 120 | ok |
| face_rings | face | 19 | 14 | 2 | 0 | 108 | 8 | - | 2 | 2 | 0 | 8/0/0 | 5.0 | 24.0 | 120 | ok |
| example_fireworks | example | 17 | 13 | 2 | 0 | 111 | 8 | - | 2 | 2 | 0 | 12/0/0 | 11.8 | 28.0 | 116 | ok |
| face_digital | face | 25 | 14 | 2 | 0 | 150 | 10 | - | 2 | 2 | 0 | 8/4/0 | 6.8 | 24.1 | 116 | ok |
| receive | app | 26 | 16 | 4 | 1 | 152 | 11 | - | 2 | 2 | 0 | 8/4/0 | 8.3 | 28.6 | 116 | ok |
| example_game_of_life | example | 19 | 13 | 2 | 0 | 130 | 9 | - | 2 | 2 | 0 | 16/0/0 | 24.7 | 44.0 | 112 | ok |
| ide | system | 35 | 18 | 4 | 3 | 199 | 14 | - | 2 | 2 | 0 | 16/4/0 | 58.9 | 76.6 | 108 | FIXED |
| winedit | service | 115 | 300 | 115 | 0 | 768 | 46 | - | 2 | 2 | 2 | 24/8/4 | 49.4 | 68.8 | 92 | FIXED |
| agentinfo | data | 100 | 202 | 100 | 91 | 5 | 2 | - | 1 | 1 | 0 | no data written | - | - | 64 | - |
| notes | app | 4 | 15 | 4 | 1 | 5 | 2 | - | 1 | 1 | 0 | no data written | - | - | 64 | - |
| timer | library | 4 | 12 | 1 | 0 | 10 | 2 | - | 1 | 1 | 0 | no data written | - | - | 64 | - |
| battery | service | 7 | 84 | 7 | 0 | 24 | 3 | - | 1 | 1 | 1 | no data written | - | - | 60 | - |
| cas10 | service | 14 | 94 | 14 | 1 | 75 | 5 | - | 1 | 1 | 1 | no data written | - | - | 60 | - |
| confirm | service | 9 | 14 | 2 | 0 | 40 | 3 | - | 1 | 1 | 0 | no data written | - | - | 60 | - |
| crypto | service | 23 | 13 | 2 | 0 | 177 | 13 | - | 1 | 1 | 0 | no data written | - | - | 60 | - |
| filetypes | service | 12 | 13 | 2 | 0 | 40 | 3 | - | 1 | 1 | 0 | no data written | - | - | 60 | - |
| http | service | 42 | 16 | 5 | 0 | 304 | 19 | - | 1 | 1 | 0 | no data written | - | - | 60 | - |
| keyboard | service | 14 | 94 | 14 | 0 | 82 | 6 | - | 1 | 1 | 1 | no data written | - | - | 60 | - |
| launcher | service | 15 | 95 | 15 | 0 | 72 | 6 | - | 1 | 1 | 1 | no data written | - | - | 60 | - |
| list | service | 7 | 81 | 4 | 0 | 22 | 2 | - | 1 | 1 | 1 | no data written | - | - | 60 | - |
| png | service | 66 | 18 | 6 | 0 | 409 | 23 | - | 1 | 1 | 0 | no data written | - | - | 60 | - |
| wrap | service | 16 | 99 | 16 | 0 | 96 | 8 | - | 1 | 1 | 1 | no data written | - | - | 60 | - |
| bargraph | app | 5 | 12 | 1 | 1 | 14 | 2 | - | 1 | 1 | 0 | 4/4/0 | 1.0 | 20.0 | 56 | ok |
| button | service | 9 | 87 | 9 | 0 | 30 | 3 | - | 1 | 1 | 1 | 0/4/4 | 0.0 | 16.1 | 56 | ok |
| calc | app | 9 | 13 | 1 | 1 | 50 | 4 | - | 1 | 1 | 0 | 4/4/0 | 2.0 | 20.1 | 56 | ok |
| clock | system | 8 | 86 | 8 | 1 | 36 | 3 | - | 1 | 1 | 1 | 4/4/0 | 1.0 | 20.1 | 56 | ok |
| paint | app | 11 | 13 | 2 | 0 | 52 | 4 | - | 1 | 1 | 0 | 4/4/0 | 1.5 | 20.0 | 56 | ok |
| power | service | 7 | 84 | 7 | 0 | 21 | 2 | - | 1 | 1 | 1 | 4/4/0 | 0.1 | 20.0 | 56 | ok |
| wallpaper | service | 8 | 86 | 8 | 0 | 29 | 3 | - | 1 | 1 | 1 | 4/4/0 | 0.5 | 20.1 | 56 | ok |
| chat | app | 14 | 92 | 11 | 1 | 77 | 6 | - | 1 | 1 | 1 | 8/4/0 | 20.0 | 40.4 | 52 | ok |
| icon | service | 18 | 100 | 18 | 0 | 114 | 8 | - | 1 | 1 | 1 | 4/4/4 | 0.2 | 20.2 | 52 | ok |
| paste | app | 17 | 99 | 15 | 1 | 114 | 9 | - | 1 | 1 | 1 | 8/4/0 | 16.2 | 37.1 | 52 | ok |
| screenfit | service | 17 | 101 | 17 | 5 | 56 | 4 | - | 1 | 1 | 1 | 8/4/0 | 6.3 | 24.0 | 52 | ok |
| scroller | service | 33 | 123 | 33 | 0 | 197 | 14 | - | 1 | 1 | 1 | 4/4/4 | 3.6 | 20.1 | 52 | ok |
| sdinspect | app | 20 | 14 | 3 | 1 | 115 | 9 | - | 1 | 1 | 0 | 8/4/0 | 13.1 | 32.3 | 52 | ok |
| settings | system | 27 | 15 | 3 | 1 | 164 | 11 | - | 1 | 1 | 0 | 8/4/0 | 4.3 | 24.4 | 52 | ok |
| sysinfo | system | 16 | 14 | 2 | 1 | 102 | 7 | - | 1 | 1 | 0 | 8/4/0 | 4.2 | 24.3 | 52 | ok |
| taskbar | service | 34 | 124 | 34 | 0 | 201 | 15 | - | 1 | 1 | 1 | 4/4/4 | 0.4 | 20.4 | 52 | ok |
| field | service | 13 | 89 | 10 | 0 | 65 | 4 | - | 1 | 1 | 1 | 0/4/12 | 0.0 | 16.0 | 48 | ok |
| folder | service | 21 | 105 | 21 | 0 | 115 | 9 | - | 1 | 1 | 1 | 8/4/4 | 8.2 | 28.5 | 48 | ok |
| frame | service | 37 | 129 | 37 | 0 | 275 | 17 | - | 1 | 1 | 1 | 4/4/8 | 35.3 | 52.3 | 48 | ok |
| wifi | device | 31 | 121 | 31 | 1 | 187 | 15 | - | 1 | 1 | 1 | 12/4/0 | 12.4 | 33.1 | 48 | ok |

Totals (53 modules; 35 wrote data of their own or were passed some; 18 built but wrote nothing past their strings; 23 hold pages now; entry 11456 bytes each):

- files: 1459 KB; text held now: 812 KB; blocks held: 107 KB; entries: 593 KB
- programs of the modules awake now: 270 KB; native code (all compiled): 0 KB
- largest load peak (one module at a time): 903 KB (desktop), 6.1 x its file
- load peak / file size: median 6.0 x, mean 5.7 x
- program kept / file size: 0.38 x (all), text held / file: 0.56 x
- pages held now: 31 (1984 KB); of them touched: 276 KB; needed in bytes (own+strings+16 KB): 799 KB
- the same with the bridge only as big as what was passed into it (at least 4 KB): 619 KB
- RAM held now for the modules (ram now: text + blocks + entry + names, and while awake program + native + pages): 3770 KB for 1459 KB of files (2.6 x)
- pages declared, those that wrote: 3456 KB; touched: 440 KB; needed in bytes: 1334 KB
- fit one page as laid out today: 32 of 35 that wrote; FIXED (own data above 40 KB): desktop (340 KB), ide (59 KB), winedit (49 KB)
- wrote nothing here, a const above 40 KB (likely a fixed address): agentdo (135168), opcode (196608), claudeapi (96000)
- log: [mem] before the shell: free internal 250 KB, PSRAM 7304 KB, largest PSRAM block 7296 KB
 | [mem] the shell made: free internal 250 KB, PSRAM 6358 KB, largest PSRAM block 6272 KB
 | [mem] they took 4038 KB (free internal 245 KB, PSRAM 2314 KB)
 | [mem] modules loaded: free internal 245 KB, PSRAM 2314 KB, largest PSRAM block 2048 KB

### The Pi card's 195 (Pi QEMU, ram mode: every module loaded, after the tour)

| module | cat | file | ram now | text | blocks | load | prog | native | D | max | now | touched own/str/br | own_hi | need | waste | 1pg |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| relay | service | 12 | 1573 | 12 | 0 | 64 | 5 | 10 | 24 | 24 | 24 | no data written | - | - | 1532 | hint |
| js | library | 8264 | 12064 | 8264 | 584 | 30026 | 1446 | 608 | 18 | 18 | 18 | 52/4/0 | 1092.0 | 1112.1 | 1096 | FIXED |
| browser | app | 39 | 1129 | 39 | 5 | 234 | 17 | 34 | 16 | 16 | 16 | 16/4/0 | 768.3 | 788.9 | 1004 | FIXED |
| agentdo | service | 21 | 383 | 21 | 0 | 147 | 10 | 21 | 5 | 5 | 5 | no data written | - | - | 316 | hint |
| desktop | service | 148 | 757 | 148 | 0 | 903 | 62 | 151 | 6 | 6 | 6 | 68/4/4 | 340.0 | 361.7 | 308 | FIXED |
| text | data | 9 | 287 | 9 | 0 | 48 | 4 | 7 | 4 | 4 | 4 | no data written | - | - | 256 | - |
| deflate | data | 12 | 293 | 12 | 0 | 62 | 5 | 9 | 4 | 4 | 4 | no data written | - | - | 252 | hint |
| terminal | system | 63 | 417 | 63 | 1 | 397 | 27 | 60 | 4 | 4 | 4 | 12/4/4 | 192.6 | 215.1 | 236 | FIXED |
| opcode | library | 130 | 583 | 130 | 21 | 740 | 53 | 112 | 4 | 4 | 4 | 28/4/0 | 212.8 | 235.0 | 224 | FIXED |
| claudeapi | service | 65 | 361 | 65 | 7 | 399 | 31 | 55 | 3 | 3 | 3 | no data written | - | - | 188 | hint |
| example_nbody | example | 11 | 229 | 11 | 2 | 61 | 5 | 9 | 3 | 3 | 3 | 4/0/0 | 5.1 | 24.0 | 188 | ok |
| example_pong | example | 17 | 247 | 17 | 2 | 121 | 8 | 17 | 3 | 3 | 3 | 12/0/0 | 68.4 | 88.0 | 180 | FIXED |
| send | app | 35 | 290 | 35 | 1 | 212 | 17 | 34 | 3 | 3 | 3 | 8/4/0 | 98.9 | 116.9 | 180 | FIXED |
| inspect | system | 25 | 265 | 25 | 1 | 168 | 11 | 25 | 3 | 3 | 3 | 16/4/0 | 66.6 | 84.5 | 172 | FIXED |
| pane | service | 29 | 276 | 29 | 0 | 199 | 12 | 32 | 3 | 3 | 3 | 12/4/4 | 65.7 | 84.1 | 172 | FIXED |
| png | service | 66 | 532 | 66 | 0 | 409 | 23 | 48 | 1 | 6 | 6 | 236/4/4 | 326.4 | 344.2 | 140 | FIXED |
| guard | system | 33 | 376 | 33 | 31 | 198 | 14 | 31 | 4 | 4 | 4 | 120/4/0 | 185.4 | 204.5 | 132 | FIXED |
| bitstream | data | 7 | 152 | 7 | 0 | 25 | 3 | 4 | 2 | 2 | 2 | no data written | - | - | 128 | hint |
| example_drawing | example | 11 | 165 | 11 | 1 | 61 | 6 | 9 | 2 | 2 | 2 | no data written | - | - | 128 | - |
| json | data | 6 | 151 | 6 | 0 | 25 | 3 | 4 | 2 | 2 | 2 | no data written | - | - | 128 | - |
| alloc | library | 6 | 149 | 6 | 0 | 14 | 2 | 2 | 2 | 2 | 2 | 4/0/0 | 0.0 | 20.0 | 124 | ok |
| array | data | 7 | 152 | 7 | 0 | 26 | 2 | 4 | 2 | 2 | 2 | 4/0/0 | 0.0 | 20.0 | 124 | ok |
| example_analog_clock | example | 16 | 181 | 16 | 2 | 96 | 7 | 17 | 2 | 2 | 2 | 4/0/0 | 4.0 | 24.0 | 124 | ok |
| example_fractal_tree | example | 16 | 181 | 16 | 2 | 96 | 7 | 17 | 2 | 2 | 2 | 4/0/0 | 4.0 | 24.0 | 124 | ok |
| example_planet | example | 12 | 167 | 12 | 2 | 64 | 6 | 10 | 2 | 2 | 2 | 4/0/0 | 4.0 | 24.0 | 124 | ok |
| hash | data | 10 | 160 | 10 | 0 | 55 | 4 | 7 | 2 | 2 | 2 | 4/0/0 | 0.0 | 20.0 | 124 | ok |
| jpeg | service | 64 | 278 | 64 | 0 | 411 | 25 | 51 | 2 | 2 | 2 | no data written | - | - | 124 | - |
| receive | app | 26 | 196 | 26 | 0 | 152 | 11 | 21 | 2 | 2 | 2 | no data written | - | - | 124 | hint |
| example_adventure | example | 31 | 225 | 31 | 6 | 219 | 14 | 36 | 2 | 2 | 2 | 8/0/0 | 5.6 | 24.0 | 120 | ok |
| example_asteroids | example | 27 | 214 | 27 | 5 | 182 | 14 | 30 | 2 | 2 | 2 | 8/0/0 | 4.3 | 24.0 | 120 | ok |
| example_bitflag | example | 19 | 190 | 19 | 3 | 148 | 9 | 20 | 2 | 2 | 2 | 8/0/0 | 4.0 | 24.0 | 120 | ok |
| example_boids | example | 20 | 191 | 20 | 3 | 151 | 9 | 20 | 2 | 2 | 2 | 8/0/0 | 7.5 | 24.0 | 120 | ok |
| example_bouncing | example | 13 | 172 | 13 | 2 | 84 | 6 | 12 | 2 | 2 | 2 | 8/0/0 | 5.2 | 24.0 | 120 | ok |
| example_gems | example | 19 | 189 | 19 | 3 | 140 | 9 | 20 | 2 | 2 | 2 | 8/0/0 | 5.3 | 24.0 | 120 | ok |
| example_lava_lamp | example | 20 | 193 | 20 | 4 | 148 | 9 | 22 | 2 | 2 | 2 | 8/0/0 | 4.4 | 24.0 | 120 | ok |
| example_matrix_rain | example | 13 | 176 | 13 | 2 | 90 | 7 | 15 | 2 | 2 | 2 | 8/0/0 | 4.6 | 24.0 | 120 | ok |
| example_pie_chart | example | 24 | 203 | 24 | 4 | 174 | 11 | 26 | 2 | 2 | 2 | 8/0/0 | 4.4 | 24.0 | 120 | ok |
| example_platformer | example | 22 | 198 | 22 | 4 | 167 | 10 | 23 | 2 | 2 | 2 | 8/0/0 | 4.6 | 24.0 | 120 | ok |
| example_rainbow | example | 20 | 194 | 20 | 3 | 156 | 9 | 23 | 2 | 2 | 2 | 8/0/0 | 5.4 | 24.0 | 120 | ok |
| example_sequencer | example | 23 | 199 | 23 | 4 | 157 | 10 | 24 | 2 | 2 | 2 | 8/0/0 | 7.0 | 24.0 | 120 | ok |
| example_snake | example | 20 | 189 | 20 | 3 | 149 | 9 | 19 | 2 | 2 | 2 | 8/0/0 | 7.2 | 24.0 | 120 | ok |
| example_spaceship | example | 30 | 220 | 30 | 5 | 208 | 15 | 32 | 2 | 2 | 2 | 8/0/0 | 4.4 | 24.0 | 120 | ok |
| example_starfield | example | 14 | 176 | 14 | 2 | 92 | 7 | 15 | 2 | 2 | 2 | 8/0/0 | 5.8 | 24.0 | 120 | ok |
| example_strdemo | example | 25 | 209 | 25 | 4 | 173 | 12 | 30 | 2 | 2 | 2 | 8/0/0 | 4.3 | 24.0 | 120 | ok |
| face_analog | face | 20 | 192 | 20 | 4 | 116 | 9 | 21 | 2 | 2 | 2 | 8/0/0 | 4.1 | 24.0 | 120 | ok |
| face_rings | face | 19 | 187 | 19 | 4 | 108 | 8 | 18 | 2 | 2 | 2 | 8/0/0 | 5.0 | 24.0 | 120 | ok |
| cdemo | library | 15 | 165 | 15 | 2 | 48 | 4 | 5 | 2 | 2 | 2 | 8/4/0 | 64.1 | 84.1 | 116 | FIXED |
| cjson | library | 972 | 1830 | 972 | 239 | 2491 | 148 | 332 | 2 | 2 | 2 | 8/4/0 | 65.0 | 84.0 | 116 | FIXED |
| dstats | library | 46 | 230 | 46 | 5 | 163 | 11 | 30 | 2 | 2 | 2 | 8/4/0 | 64.2 | 84.0 | 116 | FIXED |
| example_calculator | example | 12 | 168 | 12 | 1 | 81 | 6 | 10 | 2 | 2 | 2 | 8/4/0 | 4.0 | 24.0 | 116 | ok |
| example_fireworks | example | 17 | 185 | 17 | 2 | 111 | 8 | 19 | 2 | 2 | 2 | 12/0/0 | 11.8 | 28.0 | 116 | ok |
| example_raycaster | example | 29 | 219 | 29 | 4 | 233 | 14 | 34 | 2 | 2 | 2 | 12/0/0 | 11.3 | 28.0 | 116 | ok |
| example_space_invaders | example | 30 | 219 | 30 | 6 | 211 | 12 | 32 | 2 | 2 | 2 | 12/0/0 | 8.1 | 28.0 | 116 | ok |
| exprcalc | library | 73 | 273 | 73 | 13 | 220 | 14 | 34 | 2 | 2 | 2 | 8/4/0 | 64.7 | 84.1 | 116 | FIXED |
| face_digital | face | 25 | 202 | 25 | 5 | 150 | 10 | 23 | 2 | 2 | 2 | 8/4/0 | 6.8 | 24.1 | 116 | ok |
| hash64 | library | 24 | 183 | 24 | 3 | 90 | 7 | 11 | 2 | 2 | 2 | 8/4/0 | 64.1 | 84.0 | 116 | FIXED |
| jsonfmt | library | 499 | 1015 | 499 | 94 | 1344 | 85 | 198 | 2 | 2 | 2 | 8/4/0 | 65.0 | 84.1 | 116 | FIXED |
| sys_canary | system | 12 | 166 | 12 | 1 | 59 | 5 | 10 | 2 | 2 | 2 | 8/4/0 | 18.0 | 36.3 | 116 | ok |
| example_dungeon | example | 47 | 268 | 47 | 8 | 353 | 23 | 52 | 2 | 2 | 2 | 16/0/0 | 15.6 | 32.0 | 112 | ok |
| example_game_of_life | example | 19 | 189 | 19 | 3 | 130 | 9 | 20 | 2 | 2 | 2 | 16/0/0 | 24.7 | 44.0 | 112 | ok |
| cortex | library | 23 | 190 | 23 | 0 | 140 | 9 | 19 | 2 | 2 | 2 | 12/4/4 | 64.4 | 84.3 | 108 | FIXED |
| sys_watchdog | system | 12 | 164 | 12 | 1 | 55 | 5 | 8 | 2 | 2 | 2 | 16/4/0 | 34.1 | 52.3 | 108 | ok |
| ide | system | 35 | 220 | 35 | 3 | 199 | 14 | 29 | 2 | 2 | 2 | 24/4/0 | 60.8 | 80.6 | 100 | FIXED |
| libm | library | 725 | 1665 | 725 | 251 | 1717 | 102 | 447 | 2 | 2 | 2 | 28/4/0 | 68.0 | 88.1 | 96 | FIXED |
| example_particle_sim | example | 12 | 167 | 12 | 2 | 75 | 5 | 10 | 2 | 2 | 2 | 36/0/0 | 33.3 | 52.0 | 92 | ok |
| winedit | service | 115 | 401 | 115 | 0 | 768 | 46 | 101 | 2 | 2 | 2 | 40/8/4 | 49.4 | 68.8 | 76 | FIXED |
| agentdomain | stub | 5 | 84 | 5 | 2 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| agentinfo | data | 100 | 268 | 100 | 91 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| angel | picture | 85 | 239 | 85 | 77 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| appgroup | stub | 5 | 83 | 5 | 2 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| bootscreen | stub | 5 | 84 | 5 | 2 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| bootspeed | stub | 5 | 83 | 5 | 1 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| canary | library | 5 | 85 | 5 | 0 | 18 | 2 | 3 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| cardtest | device | 5 | 82 | 5 | 0 | 10 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| cas10split | stub | 6 | 86 | 6 | 3 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| clocksync | stub | 6 | 86 | 6 | 3 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| conntemp | stub | 7 | 87 | 7 | 3 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| cyw43455_fw | firmware | 1295 | 86 | 1 | 8 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| detect | translate | 5 | 84 | 5 | 0 | 17 | 2 | 2 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| domainroll | stub | 5 | 83 | 5 | 2 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| drivers | stub | 6 | 86 | 6 | 3 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| elfhdr | translate | 6 | 87 | 6 | 0 | 21 | 3 | 4 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| epoch | library | 4 | 84 | 4 | 0 | 14 | 2 | 3 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| filesort | stub | 9 | 92 | 9 | 6 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| fit | stub | 5 | 83 | 5 | 1 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| flipper | stub | 5 | 84 | 5 | 2 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| fmt | data | 7 | 88 | 7 | 0 | 28 | 3 | 3 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| font_boldobl | font | 8 | 88 | 8 | 4 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| font_oblique | font | 7 | 88 | 7 | 4 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| font_regular | font | 7 | 88 | 7 | 4 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| font_sans | font | 7 | 88 | 7 | 4 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| font_serif | font | 7 | 88 | 7 | 4 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| forgeexport | stub | 6 | 86 | 6 | 3 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| forgelist | stub | 6 | 85 | 6 | 2 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| frames | folder | 0 | 77 | 1 | 0 | 0 | 0 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| frameslice | stub | 6 | 85 | 6 | 2 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| gfx_demo | demo | 5 | 83 | 5 | 0 | 11 | 2 | 2 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| gguf | stub | 7 | 87 | 7 | 3 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| hardening | stub | 12 | 97 | 12 | 8 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| help | system | 7 | 86 | 7 | 3 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| huffman | data | 9 | 93 | 9 | 0 | 46 | 3 | 5 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| hwgrant | stub | 5 | 83 | 5 | 1 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| i64 | library | 27 | 132 | 27 | 0 | 160 | 11 | 19 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| iconsize | stub | 5 | 84 | 5 | 2 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| input | input | 6 | 91 | 6 | 0 | 32 | 4 | 6 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| iot | stub | 6 | 86 | 6 | 3 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| kernelout | stub | 7 | 88 | 7 | 4 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| keypad | stub | 5 | 84 | 5 | 2 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| limits | stub | 9 | 92 | 9 | 6 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| math | math | 6 | 86 | 6 | 0 | 26 | 2 | 3 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| memcpy | data | 5 | 84 | 5 | 0 | 18 | 2 | 2 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| motion | stub | 5 | 85 | 5 | 2 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| nbdata | stub | 5 | 83 | 5 | 2 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| netfilter | stub | 5 | 83 | 5 | 2 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| network | stub | 13 | 100 | 13 | 10 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| notes | app | 4 | 81 | 4 | 1 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| pane_welcome | document | 5 | 83 | 5 | 2 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| pipefast | stub | 5 | 83 | 5 | 2 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| program_math | program | 4 | 82 | 4 | 1 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| program_text | program | 4 | 82 | 4 | 1 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| program_time | program | 4 | 82 | 4 | 1 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| qrcode | stub | 5 | 83 | 5 | 2 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| quiet | stub | 7 | 88 | 7 | 4 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| ramload | stub | 11 | 96 | 11 | 8 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| rings | stub | 14 | 101 | 14 | 10 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| rng | math | 5 | 85 | 5 | 0 | 19 | 2 | 3 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| roadmap | stub | 19 | 111 | 19 | 15 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| rollback | stub | 12 | 98 | 12 | 9 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| runner | service | 10 | 98 | 10 | 0 | 52 | 4 | 8 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| scroll | ui | 8 | 92 | 8 | 0 | 34 | 3 | 6 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| slice_beads | slice | 4 | 81 | 4 | 1 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| slice_gold | slice | 4 | 81 | 4 | 1 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| slice_neon | slice | 4 | 81 | 4 | 1 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| slice_rope | slice | 4 | 81 | 4 | 1 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| sort | data | 7 | 86 | 7 | 0 | 26 | 2 | 2 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| statusicons | stub | 6 | 86 | 6 | 3 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| string | data | 4 | 83 | 4 | 0 | 14 | 2 | 2 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| swapcard | stub | 6 | 86 | 6 | 3 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| testpic | picture | 9 | 91 | 9 | 5 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| tinypic | picture | 4 | 82 | 4 | 1 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| trash | stub | 7 | 87 | 7 | 3 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| volume | stub | 4 | 81 | 4 | 1 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| wasmhdr | translate | 8 | 90 | 8 | 0 | 28 | 3 | 4 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| watch | stub | 16 | 105 | 16 | 12 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| watchdog | library | 5 | 86 | 5 | 0 | 22 | 3 | 3 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| watchsd | stub | 8 | 89 | 8 | 4 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| watchui | stub | 10 | 93 | 10 | 7 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| wifirefresh | stub | 4 | 82 | 4 | 1 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| wifisave | stub | 5 | 84 | 5 | 2 | 5 | 2 | 1 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| zlib | data | 5 | 84 | 5 | 0 | 14 | 2 | 2 | 1 | 1 | 1 | no data written | - | - | 64 | - |
| battery | service | 7 | 87 | 7 | 0 | 24 | 3 | 3 | 1 | 1 | 1 | no data written | - | - | 60 | - |
| confirm | service | 9 | 91 | 9 | 0 | 40 | 3 | 5 | 1 | 1 | 1 | no data written | - | - | 60 | - |
| crypto | service | 23 | 135 | 23 | 0 | 177 | 13 | 24 | 1 | 1 | 1 | no data written | - | - | 60 | - |
| cursor | data | 5 | 87 | 5 | 0 | 22 | 3 | 4 | 1 | 1 | 1 | 4/0/0 | 0.0 | 20.0 | 60 | ok |
| f64 | library | 84 | 251 | 84 | 0 | 610 | 35 | 57 | 1 | 1 | 1 | no data written | - | - | 60 | - |
| filetypes | service | 12 | 97 | 12 | 3 | 40 | 3 | 5 | 1 | 1 | 1 | no data written | - | - | 60 | - |
| http | service | 42 | 174 | 42 | 0 | 304 | 19 | 39 | 1 | 1 | 1 | no data written | - | - | 60 | - |
| ip | service | 8 | 90 | 8 | 0 | 31 | 3 | 5 | 1 | 1 | 1 | no data written | - | - | 60 | - |
| keyboard | service | 14 | 106 | 14 | 0 | 82 | 6 | 12 | 1 | 1 | 1 | no data written | - | - | 60 | - |
| launcher | service | 15 | 107 | 15 | 0 | 72 | 6 | 11 | 1 | 1 | 1 | no data written | - | - | 60 | - |
| list | service | 7 | 86 | 7 | 0 | 22 | 2 | 2 | 1 | 1 | 1 | no data written | - | - | 60 | - |
| paste | app | 17 | 116 | 17 | 0 | 114 | 9 | 15 | 1 | 1 | 1 | no data written | - | - | 60 | - |
| regex | data | 6 | 86 | 6 | 0 | 23 | 2 | 3 | 1 | 1 | 1 | 4/0/0 | 0.0 | 20.0 | 60 | ok |
| source | service | 8 | 91 | 8 | 0 | 35 | 3 | 5 | 1 | 1 | 1 | no data written | - | - | 60 | - |
| timer | library | 4 | 82 | 4 | 0 | 10 | 2 | 2 | 1 | 1 | 1 | 4/0/0 | 0.0 | 20.0 | 60 | ok |
| wrap | service | 16 | 111 | 16 | 0 | 96 | 8 | 12 | 1 | 1 | 1 | no data written | - | - | 60 | - |
| bargraph | app | 5 | 84 | 5 | 1 | 14 | 2 | 2 | 1 | 1 | 1 | 4/4/0 | 1.0 | 20.0 | 56 | ok |
| calc | app | 9 | 95 | 9 | 1 | 50 | 4 | 7 | 1 | 1 | 1 | 4/4/0 | 2.0 | 20.1 | 56 | ok |
| clock | system | 8 | 91 | 8 | 1 | 36 | 3 | 5 | 1 | 1 | 1 | 4/4/0 | 1.0 | 20.1 | 56 | ok |
| cyw43 | device | 81 | 279 | 81 | 0 | 580 | 38 | 85 | 1 | 1 | 1 | 4/4/0 | 0.6 | 23.2 | 56 | ok |
| devices | system | 8 | 91 | 8 | 1 | 37 | 3 | 5 | 1 | 1 | 1 | 4/4/0 | 1.1 | 20.1 | 56 | ok |
| paint | app | 11 | 97 | 11 | 1 | 52 | 4 | 7 | 1 | 1 | 1 | 4/4/0 | 1.5 | 20.0 | 56 | ok |
| pointer | service | 5 | 83 | 5 | 1 | 10 | 2 | 1 | 1 | 1 | 1 | 0/4/4 | 0.0 | 16.0 | 56 | ok |
| power | service | 7 | 87 | 7 | 0 | 21 | 2 | 3 | 1 | 1 | 1 | 4/4/0 | 0.1 | 20.0 | 56 | ok |
| sdio | device | 22 | 128 | 22 | 0 | 115 | 9 | 22 | 1 | 1 | 1 | 4/4/0 | 1.0 | 20.6 | 56 | ok |
| button | service | 9 | 92 | 9 | 0 | 30 | 3 | 5 | 1 | 1 | 1 | 0/4/8 | 0.0 | 16.1 | 52 | ok |
| chat | app | 14 | 105 | 14 | 1 | 77 | 6 | 11 | 1 | 1 | 1 | 8/4/0 | 20.0 | 40.4 | 52 | ok |
| fonts | service | 7 | 87 | 7 | 0 | 27 | 3 | 3 | 1 | 1 | 1 | 8/4/0 | 7.3 | 24.0 | 52 | ok |
| repl | app | 16 | 111 | 16 | 1 | 96 | 7 | 13 | 1 | 1 | 1 | 8/4/0 | 16.0 | 36.1 | 52 | ok |
| screenfit | service | 17 | 109 | 17 | 5 | 56 | 4 | 8 | 1 | 1 | 1 | 8/4/0 | 4.6 | 24.0 | 52 | ok |
| scroller | service | 33 | 160 | 33 | 0 | 197 | 14 | 37 | 1 | 1 | 1 | 4/4/4 | 3.6 | 20.1 | 52 | ok |
| sdinspect | app | 20 | 122 | 20 | 1 | 115 | 9 | 18 | 1 | 1 | 1 | 8/4/0 | 13.1 | 32.3 | 52 | ok |
| settings | system | 27 | 137 | 27 | 1 | 164 | 11 | 23 | 1 | 1 | 1 | 8/4/0 | 4.3 | 24.4 | 52 | ok |
| sysinfo | system | 16 | 112 | 16 | 1 | 102 | 7 | 13 | 1 | 1 | 1 | 8/4/0 | 4.3 | 24.3 | 52 | ok |
| tasks | system | 10 | 102 | 10 | 6 | 50 | 4 | 7 | 1 | 1 | 1 | 8/4/0 | 6.2 | 24.1 | 52 | ok |
| todo | system | 6 | 89 | 6 | 3 | 23 | 2 | 3 | 1 | 1 | 1 | 8/4/0 | 10.4 | 28.0 | 52 | ok |
| wallpaper | service | 8 | 91 | 8 | 0 | 29 | 3 | 5 | 1 | 1 | 1 | 4/4/4 | 0.6 | 20.1 | 52 | ok |
| folder | service | 21 | 123 | 21 | 0 | 115 | 9 | 18 | 1 | 1 | 1 | 8/4/4 | 8.2 | 28.5 | 48 | ok |
| wifi | device | 31 | 149 | 31 | 1 | 187 | 15 | 28 | 1 | 1 | 1 | 8/4/4 | 8.1 | 29.1 | 48 | ok |
| field | service | 13 | 99 | 13 | 0 | 65 | 4 | 7 | 1 | 1 | 1 | 0/4/16 | 0.0 | 16.0 | 44 | ok |
| register | service | 6 | 85 | 6 | 0 | 14 | 2 | 2 | 1 | 1 | 1 | 12/4/4 | 14.2 | 32.0 | 44 | ok |
| files | system | 16 | 120 | 16 | 7 | 101 | 8 | 15 | 1 | 1 | 1 | 20/4/0 | 22.6 | 40.1 | 40 | ok |
| frame | service | 37 | 165 | 37 | 0 | 275 | 17 | 36 | 1 | 1 | 1 | 4/4/16 | 35.3 | 52.3 | 40 | ok |
| icon | service | 18 | 123 | 18 | 0 | 114 | 8 | 22 | 1 | 1 | 1 | 4/4/16 | 0.3 | 20.2 | 40 | ok |
| taskbar | service | 34 | 155 | 34 | 0 | 201 | 15 | 31 | 1 | 1 | 1 | 4/4/16 | 0.4 | 20.4 | 40 | ok |
| cas10 | service | 14 | 103 | 14 | 1 | 75 | 5 | 8 | 1 | 1 | 1 | 8/4/16 | 8.8 | 28.0 | 36 | ok |

Totals (196 modules; 89 wrote data of their own or were passed some; 107 built but wrote nothing past their strings; 196 hold pages now; entry 11544 bytes each):

- files: 15014 KB; text held now: 13720 KB; blocks held: 1716 KB; entries: 2210 KB
- programs of the modules awake now: 2943 KB; native code (all compiled): 4040 KB
- largest load peak (one module at a time): 30026 KB (js), 3.6 x its file
- load peak / file size: median 4.2 x, mean 3.5 x
- program kept / file size: 0.20 x (all), text held / file: 0.91 x
- pages held now: 341 (21824 KB); of them touched: 1672 KB; needed in bytes (own+strings+16 KB): 6219 KB
- the same with the bridge only as big as what was passed into it (at least 4 KB): 5215 KB
- RAM held now for the modules (ram now: text + blocks + entry + names, and while awake program + native + pages): 46471 KB for 15014 KB of files (3.1 x)
- pages declared, those that wrote: 12416 KB; touched: 1596 KB; needed in bytes: 6219 KB
- fit one page as laid out today: 68 of 89 that wrote; FIXED (own data above 40 KB): js (1092 KB), browser (768 KB), desktop (340 KB), terminal (193 KB), opcode (213 KB), example_pong (68 KB), send (99 KB), inspect (67 KB), pane (66 KB), png (326 KB), guard (185 KB), cdemo (64 KB), cjson (65 KB), dstats (64 KB), exprcalc (65 KB), hash64 (64 KB), jsonfmt (65 KB), cortex (64 KB), ide (61 KB), libm (68 KB), winedit (49 KB)
- wrote nothing here, a const above 40 KB (likely a fixed address): relay (589824), agentdo (135168), deflate (229376), claudeapi (96000), bitstream (65536), receive (99440)
- log: [mem] modules took 66084 KB of RAM (heap 68222 KB used of 384 MB)
