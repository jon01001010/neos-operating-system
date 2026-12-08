# NEos

NEos is a small operating system for the Raspberry Pi 3B / 3B+ (and QEMU
`raspi3b`). Everything above the kernel is an **NB module**: NB is
WebAssembly written as text, one instruction per WASM opcode. The
desktop, the terminal, the IDE and every app are modules; the kernel only
registers them and routes calls between them.

## Build and run

```
sudo apt install gcc-aarch64-linux-gnu picolibc-aarch64-linux-gnu qemu-system-arm \
                 dosfstools mtools

make          # build/kernel8.img — the kernel only; it contains no modules
make card     # build/card.img — an SD card image: kernel8.img + MODULES/
make run      # boot the card image in QEMU, serial on the terminal (no display)
make check    # native tests: NB runtime, FAT, Opcode compiler, every module compiles
make clean
```

The kernel and the modules are separate. `kernel8.img` is the kernel,
runtime, drivers and host calls. Every module is a `.nb` text file in a
`MODULES` folder beside it on the card's FAT partition; the kernel reads
and compiles them at boot, and each module saves into its own file.

To see the screen under QEMU, use the helpers in `tools/qemu/` (see
`docs/MULTI_QEMU.md`); they boot `build/card.img`. QEMU's raspi3b
always has four cores, but NEos runs on one by default (four froze the
Pi at random). To use more, build with
`make EXTRA_CFLAGS=-DNEOS_SKIP_CORES=0` (a mask of cores 1-3 not to
start: 0 starts all four, 0xC two, 0xE, the default, one). For real hardware,
copy `kernel8.img` and the `MODULES` folder to the card (see
`docs/SD_CARD_SETUP.md`); `dist/neos-sdcard.zip` holds both. Output is
the display at its own size (800x480 on the 7" DSI panel) and the keyboard is the serial console (115200 8N1).

## Using it

| Key | Action |
|-----|--------|
| Ctrl-L | open any module (Up/Down, Enter, Esc) |
| Ctrl-P | desktop icons: arrows choose, Enter opens |
| Ctrl-N | next window |
| Ctrl-W | close window |
| Ctrl-E | move/resize the window: arrows, `-`/`+` width, `[`/`]` height, Enter |
| Ctrl-O | open the editor (winedit) for the focused window's module |
| Ctrl-S | show the focused module's `.nb` text, or go back |
| Ctrl-U / Ctrl-F | scroll the focused window a page up / down (also Page Up / Page Down) |
| Home / End | scroll the focused window to the top / to the end |
| Shift-Left / Shift-Right | scroll the focused window left / right |
| Ctrl-G | in the IDE: register the text in the editor as a module |
| Ctrl-T | in the IDE: run the current line (`function args`: the kernel finds the module) |

Other keys go to the focused window.

## How it fits together

- **The kernel is a trampoline.** `kernel/kernel.c` keeps the table of
  modules and functions and dispatches `kernel_call(module, fn, args)`.
- **Modules talk only through the kernel, and know only functions.** A
  module names the function it calls, never another module; the kernel
  finds who provides it. So every exported function name is unique,
  which `make check` and the loader check. The same holds for what the
  user types (`call abs_i -5` in the terminal), program steps, data
  passed between modules (`buf`/`out` arguments, copied by the kernel)
  and the C side: no module, header or loader names another module.
- **Modules register themselves.** Every `.nb` file in the card's `MODULES`
  folder is read and registered at boot; the kernel image contains none.
  Apps are discovered by the desktop from what the kernel has registered.
  New modules can be loaded while running.
- **Every core is used.** At boot core 0 releases the other cores
  (the Pi firmware's spin table) and counts those that answer. The
  kernel places modules on them by measured load: core 0 keeps the
  desktop and drawing, a heavy module (Doom) gets a core to itself,
  light modules share the rest. A call into a module on another core
  is queued there; see "Cores" in `docs/MODULES.md`.
- **Every call is counted, and can be clamped.** The kernel counts, for
  each module, the calls it makes and receives, calls per second, the
  modules it reaches and the changes it makes to other modules' files,
  and checks each module's clamp (open, limited, own, hard) on every
  call it makes. The `guard` module is the policy: trust and clamp per
  module in its own file; for now every module is open. In the
  terminal: `running`, `calls`, `calls NAME`, `help calls`. See
  "Counting and clamps" in `docs/MODULES.md`.
- **Nothing runs while idle.** The boot loop calls the desktop, which
  returns how long it can wait; the CPU then sleeps (WFI) until a key
  arrives or that time passes. Only windows that asked for a repaint
  period (the clock, the system summary) are redrawn.

- **Every module is a `.nb` file**, compiled from its text by the running
  system. Each starts with a Cas9 header holding all the file's
  information. C is used only for the kernel, the NB runtime, drivers
  and host calls.
- **Each file ends with a Cas10 footer** holding its saved state and
  parameters. Larger content, such as the text of a note, is a data
  block just before the footer, which the footer points to by name.
  A changed module is saved into its own `.nb` file on the card once
  the keyboard goes quiet. There is no other store: the files are the
  modules.
- **Modules do not draw themselves.** `winedit`, the editor, draws a
  window for any module from its header and footer, where its parameters
  and data can be changed. The older apps still carry their own drawing.
- **Stubs are the to-do list.** Unfinished parts (network, volume)
  are stub apps that say what they need. The To Do window lists
  whatever is still a stub.
- **A module need not be code.** The header says what the content is
  (`format:`) and which module shows it (`decoder:`). A picture is a
  module holding a PNG file as hex text, decoded and drawn by the `png`
  module; `tools/png2nb.py` makes one from a `.png`.
- **Programs use every function.** A program is a module whose steps are
  text (`call abs_i -42`, `if 10 call ...`, `$` for the last
  result); the `cortex` module runs it through the kernel and shows each
  step's result. Open one and press `r`. `inspect` lists every module's
  functions with their number of arguments.

See `docs/MODULES.md` for how to write a module or an app.

## Source tree

| Path | Contents |
|------|----------|
| `arch/arm64/` | Boot stub, starting the other cores, exception vectors, idle sleep, linker script. |
| `init/` | `kernel_main.c`: hardware bring-up, module registration, idle loop. |
| `kernel/` | The kernel: module registry, call dispatch, per-core call queues, placement of modules on cores. |
| `nb/` | NB runtime (parser, validator, bytecode emitter, interpreter). |
| `host/` | Host services modules call through the kernel: draw, time, keys, persist, registry, dispatch, cortex (programs), audio, clipboard, log. |
| `shell/` | `shell_host.c`: loads modules into the runtime and binds their externs to kernel calls. |
| `fs/` | FAT16/FAT32 reader and writer for the module files on the card. |
| `drivers/rpi/` | Mailbox, framebuffer, block device, SD card (EMMC and SDHOST), keyboard stub. |
| `lib/` | Picolibc syscall stubs, 8x16 font. |
| `modules/shell/` | The desktop and the apps. |
| `modules/genesis/` | The Opcode compiler (`genesis_opcode.nb`) and the library modules still in use (what Opcode programs call, the cortex and its format readers, the PNG/zlib chain, math, ...). The unused practice modules are in `attic/modules/genesis/`. |
| `modules/demo/`, `modules/tests/` | Demo and runtime test programs. (The old second module set `modules/cortex/` is in `attic/modules/cortex/`.) |
| `tests/` | Native C tests run by `make check`. |
| `tools/` | QEMU helpers (including `mkcard.py`, which builds a card image) and the Node.js NB toolchain. |
| `web/` | Single-file browser builds. |
| `docs/` | Module guide, port notes, journals, screenshots, logs. |
| `dist/` | Made by the build: the SD card zip, `kernel8.img`, `kernel8-4core.img`, and the watch's image (`dist/watch/`). Not in this repository. |
| `attic/` | Superseded sources, kept in the working copy only. Not in this repository. |

## Toolchain variants

The first upload's converters (`c2nb-v9.js`, `arm2nb.js`, `wasm2nb.js`,
`nb2c.js` and the variants beside them) are in `attic/tools/toolchain/`
since 2026-12-02: `tools/pipeline/` has their newer copies and the C
translator NEos uses (`tools/pipeline/c2nb.sh`).

## Third-party code

- `third_party/cherryusb/` — CherryUSB, the USB host stack for the keyboard and mouse (glue in `drivers/usb_cherry/`). LdB's older polled driver is in `attic/ldb-usb/`.
- `third_party/bzt-raspi3/` — bzt's delay routines (MIT), used by `drivers/rpi/pi_timer.c`.

## Bringing code in from other languages

`tools/pipeline/` is the conversion pipeline: JavaScript, Python, C, Java,
CSS, HTML, ARM assembly and WebAssembly go in, NB comes out (and NB can go
back out as ARM assembly, C, Verilog or WebAssembly). Run
`tools/pipeline/INSTALL.sh` once; it needs `node` and `gcc`.

The converters produce NB code. `tools/mkmodule.py` completes that code
into a module this kernel loads, by adding the Cas9 header and the Cas10
footer:

```
node tools/pipeline/pipeline/js2nb.js mycode.js > mycode.code.nb
tools/mkmodule.py mycode mycode.code.nb -o modules/demo/mycode.nb
make check && make card
```

On the running system the module's exported functions can be called from
the repl window: `mycode myfunction 1 2`.

## Programs converted from elsewhere

`tools/nb_relocate.py` moves a fixed memory area of a converted `.nb`
down, so it declares only the memory it uses. doom.nb, made with the
pipeline, keeps its globals and scratch just above 64 MB; its game and
heap reach 32 MB. Moving that area to page 512:

```
tools/nb_relocate.py doom.nb doom-32mb.nb --from 1024 --to 512 --pages 2
```

declares 514 pages instead of 1028. Over 1,500 game ticks the moved
file draws exactly what the original draws.

## Licence

NEos is licensed under either of the [Apache License 2.0](LICENSE-APACHE)
or the [MIT license](LICENSE-MIT), at your option. Contributions are
taken under the same terms. Code and fonts made by others keep their own
licences (MIT, BSD-style, Bitstream Vera): see
[docs/THIRD_PARTY.md](docs/THIRD_PARTY.md) and [LICENSES/](LICENSES/).
