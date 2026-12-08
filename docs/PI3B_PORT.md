> This is the note from the original bring-up. File locations and the
> boot sequence have changed since; see the top-level README.

# neos-host on a Raspberry Pi 3B — bare metal, HDMI, storage, USB

This builds the complete production neos-host stack — kernel, nb_runtime
(parse + validate + emit + interp), every host_* driver, and the shell_host
composition layer — for **bare-metal AArch64**, with **no Linux** underneath.

The same `kernel8.img` runs on:

- **QEMU** (`make run`) — emulated `raspi3b` machine, mailbox + framebuffer
  faithfully emulated. Confirmed to produce a real HDMI image.
- **A real Pi 3B** — drop the .img on a FAT32 SD card with the standard
  Pi firmware blobs, plug in HDMI, power on, and the rasterizer paints
  directly to your screen.

## Output

When run on QEMU with display capture, the emulated HDMI surface looks like:

```
( yellow circle, red rectangle, white diagonal stroke,
  on a dark blue background )
```

UART produces:

```
================================================
  neos-host on Pi 3B (HDMI + storage + USB)
================================================

[probe] mailbox: ok  fw_rev=0x000548e1
[fb] HDMI 320x200 allocated at 0x3c100000 (pitch=1280, 256000 bytes)
[disk] using RAM block device (32768 blocks of 512 bytes)
  block round-trip: ok
[kbd] USB keyboard: stub-active (drain returned 0 events)
------------------------------------------------
[shell] shell_create(320x200)
  host_draw rebound to HDMI surface
[nb] load + call add_mul(7, 3) ... rc=0 returned=50 expected=50 ✓
------------------------------------------------
[draw] rendering scene ...
  framebuffer: 320x200  pixels=ok  [LIVE on HDMI]
  | ASCII preview matching the rendered scene ... |
[input] poll real keyboard (fallback: scripted) ...
  no real keys; injected 4 scripted events
  shell_run(3) ticked=3
```

## Architecture

### What's in the box

| Layer | Files | LOC | Source |
|-------|-------|-----|--------|
| Boot stub | arch/arm64/boot.S | 30 | new |
| Picolibc syscalls | lib/syscalls.c | 110 | new |
| VideoCore mailbox | drivers/rpi/pi_mailbox.{c,h} | 100 | new |
| HDMI framebuffer | drivers/rpi/pi_fb.{c,h} | 80 | new |
| Block device + EMMC stub | drivers/rpi/pi_block.{c,h} | 70 | new |
| USB keyboard stub | drivers/rpi/pi_kbd.{c,h} | 40 | new |
| Test driver | init/kernel_main.c | 200 | new |
| Linker script | arch/arm64/link.ld | 30 | new |
| Makefile | Makefile | 70 | new |
| **neos-host** | kernel/, host/, nb/, shell/ | ~7000 | **unmodified from upstream** |

Total scaffolding: ~730 lines new code; everything else is the production
neos-host source dropped in untouched.

### Boot sequence

```
Pi firmware loads kernel8.img to 0x80000
       ↓
boot.S: park cores 1-3, set up sp, enable FP/SIMD, zero BSS, call kernel_main
       ↓
kernel_main probes the GPU via pi_mailbox.c
       ↓
pi_fb.c asks VC4 for an HDMI framebuffer (32 bpp, requested resolution)
       ↓
pi_block.c initializes RAM block device (or, when written, EMMC SD card)
       ↓
shell_create() — production neos-host composition: kernel + nb_runtime + 6 drivers
       ↓
host_draw_reconfigure rebinds the rasterizer to the HDMI surface
       ↓
NB program loaded from string, parsed, validated, bytecode-emitted
       ↓
shell_call runs add_mul(7, 3) -> 50 through the bytecode interpreter
       ↓
Drawing calls: clear, circle, rect, line — all via shell_call → kernel_call
       → host_draw → directly into HDMI framebuffer
       ↓
shell_run(3) — three frames including input polling
```

### What cleanly separates new code from neos-host

Every driver in this scaffolding (pi_mailbox, pi_fb, pi_block, pi_kbd) is a
**leaf C file** that doesn't include any neos-host header. They produce
buffers/events that `kernel_main.c` then plumbs into the appropriate
`host_*_register` or `host_*_reconfigure` call. The neos-host source in
`kernel/`, `host/`, `nb/` and `shell/` is byte-identical to upstream.

## Build & run

```
sudo apt install \
    qemu-system-arm \
    gcc-aarch64-linux-gnu \
    picolibc-aarch64-linux-gnu

make            # builds build/kernel8.img
make run        # boots in QEMU; UART -> terminal
make debug      # boots paused, GDB on :1234
make check      # native tests of the NB parser/validator/interpreter
make clean
```

## Running on real Pi 3B hardware

1. Format an SD card as FAT32.
2. Copy these files from the Raspberry Pi firmware repo onto the card:
   - `bootcode.bin`
   - `start.elf`
   - `fixup.dat`
   (https://github.com/raspberrypi/firmware/tree/master/boot)
3. Copy `build/kernel8.img` (or the prebuilt `dist/kernel8.img`) onto the card.
4. Create `config.txt` on the card with:
   ```
   arm_64bit=1
   enable_uart=1
   ```
5. Insert SD, plug in HDMI, plug in USB-TTL serial to GPIO 14/15 + GND
   (115200 8N1 if you want to see UART output too), power on.
6. The rasterizer's output appears on HDMI; UART log mirrors what you
   saw in QEMU.

## What's stubbed and what's complete

| Component | Status |
|-----------|--------|
| Kernel + module registry | ✅ production neos-host |
| NB toolchain (parse → interp) | ✅ production neos-host |
| Software rasterizer | ✅ production neos-host |
| host_log over UART | ✅ working end-to-end |
| host_persist memory backend | ✅ working |
| host_input scripted backend | ✅ working |
| host_audio buffer backend | ✅ working |
| **HDMI framebuffer via mailbox** | ✅ **working on QEMU + real Pi** |
| **Block device interface** | ✅ working with RAM backing |
| **EMMC SD-card driver** | 🚧 stub — interface ready, needs ~1500 LOC of CMD0..CMD18 |
| **USB host stack + HID class** | 🚧 stub — interface ready, needs USB driver (~3000 LOC) |
| FAT32 read/write | 🚧 not yet wired (FatFs port would slot in above pi_block) |

When the EMMC and USB drivers get filled in, no other code in the project
changes: `pi_block_init_emmc()` returns success in `kernel_main.c`'s normal
path, `pi_kbd_poll()` returns real key events, and the same neos-host
modules sitting on top start using physical storage and physical input.

That clean separation is the architectural payoff of doing the bring-up
this way: the scaffolding is small (~730 LOC), the production code is
untouched, and each driver can be replaced independently.
