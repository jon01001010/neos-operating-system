# NEos

An operating system for the Raspberry Pi 3B+ (bare metal, AArch64) and an
ESP32-S3 watch (Waveshare ESP32-S3-Touch-AMOLED-2.06). Begun April 2026.

## The architecture

- **Everything is a module.** A module is one `.nb` file: NB, WebAssembly
  as text. A cas9 header on top (name, category, what it is), the code and
  its data blocks in the middle, a cas10 footer at the end (its settings as
  `// key: value` lines). Programs, drivers, pictures and documents are all
  modules. Nothing ships compiled; the device compiles the text.
- **The kernel is a trampoline.** A call names only the function; the
  kernel finds the module that exports it and passes the call on. Every
  call between modules goes through it. Event driven: nothing runs unless
  something happened.
- **Sandbox.** Each module has its own bounds-checked memory and copies,
  never shares, what it passes. Modules sit in domains: the system's, or
  fenced (from outside). Every resource has a limit: calls a second,
  memory, call depth, work per call (guard.nb, meter.nb).
- **Persistence.** A module's settings live in its own footer and its data
  in its own blocks, written back to its file. When memory runs short, an
  idle module's state is written to the card and read back on its next
  call.
- **Hot swap.** A module can be replaced while the system runs: from the
  IDE on the device, by the agent, or sent over wifi to the watch. No
  reboot.
- **Lazy.** A module that is not open is not built: its functions are
  listed from a table (MODULES/INDEX.TXT) and it is built at its first
  call. Idle modules park and hold no memory.
- **Many devices, one set of modules.** The same `.nb` files run on the Pi
  and the watch. A profile (screenfit.nb) sets footer values for each
  screen; the port answers the few device calls.
- **One place per behaviour.** Buttons, lists, scrolling, typed text,
  yes/no, saving, icons: each is one shared module that every app uses.
  An app only supplies its content. A change is a new footer key with a
  default in that module.
- **The pipeline translates C.** `tools/pipeline` turns C (through clang to
  WASM) into readable NB modules, each function under its C name, its
  source carried inside. cJSON, MuJS (JavaScript), musl's libm and a QR
  generator come in this way, checked against the native C.

## Road map

- **Kernel out.** Move the big C parts (network, TLS, drawing, storage,
  USB, the NB toolchain) out of the kernel into modules, one at a time,
  each tested before the next. The kernel ends small and never changes;
  NEos grows by modules only.
- **PineTab2 (RK3566).** Boot NEos as a UEFI app through U-Boot's UEFI:
  the firmware's screen, disk and keyboard first (a UEFI probe already
  runs in QEMU: `tools/uefi/run.sh`). Then its own drivers one at a time,
  each a module: touch, eMMC/SD, USB, battery, wifi last.
- **NEos on an FPGA.** NB run by hardware: a small CPU whose instructions
  are NB's, the kernel's call table as logic, each module's memory
  checked by the hardware (the domains as gates). Checked in a simulator
  against the interpreter call by call, then on a board (ULX3S, ECP5,
  open tools). The kernel's C shrinks to what the FPGA cannot do.

## Rules

- Modules before kernel changes. What a module can do is done in a
  module. A kernel change is only ever a general mechanism, never a
  feature.
- Before adding code to a module, ask whether another module has or will
  have the same behaviour. If so, it goes in the shared module.
- Every new resource a module can use gets a limit, even if switched off.
- The quietest machine: nothing runs unless the person asked or something
  shown changes. No timers for their own sake. What is not running holds
  no memory.
- Test off the device first: `make check`, then QEMU, then the device.
- After editing a module's footer: `python3 tools/cas10_align.py`.
- Plain words in code, comments and commits.

## Build and test

- `make` builds `build/kernel8.img`. `make check` runs every test.
- QEMU: `make card`, `python3 tools/qemu/qemu_start.py --sd build/card.img`.
- The watch: `ports/esp32s3-watch/neos` (ESP-IDF).
- `docs/FOOTER-KEYS.md` lists every footer key; `modules/shell/sdk.nb` is
  the guide for writing an app.
