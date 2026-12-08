# SD card preparation for Pi 3B with NEos kernel + EMMC driver

## What goes on the card

Single FAT32 partition (whole card or first partition; Pi firmware
reads from the first FAT32 partition by default). Five files at root:

| File           | Source                                       | Role                             |
|----------------|----------------------------------------------|----------------------------------|
| bootcode.bin   | raspberrypi/firmware/boot                    | First-stage bootloader           |
| start.elf      | raspberrypi/firmware/boot                    | VideoCore (GPU) firmware         |
| fixup.dat      | raspberrypi/firmware/boot                    | Memory-split table for start.elf |
| kernel8.img    | This tree (`make`)                           | Our 64-bit kernel                |
| config.txt     | (see below)                                  | Pi firmware config               |

## config.txt

```
arm_64bit=1
enable_uart=1
core_freq=250
```

`arm_64bit=1` tells the firmware to start the cores in AArch64 mode and
load `kernel8.img` (rather than `kernel.img` for 32-bit).

`enable_uart=1` keeps mini-UART out of the way of the CPU clock; lets
us see UART output via GPIO 14/15 at 115200 8N1.

`core_freq=250` pins the core clock so UART baud stays stable. Without
it the firmware will scale the clock and UART rates drift.

## Setup steps

```sh
# Get firmware blobs
wget -P /tmp/pifw \
  https://github.com/raspberrypi/firmware/raw/master/boot/bootcode.bin \
  https://github.com/raspberrypi/firmware/raw/master/boot/start.elf \
  https://github.com/raspberrypi/firmware/raw/master/boot/fixup.dat

# (Format SD card as FAT32 — exact command depends on OS, e.g. on Linux:
#   sudo mkfs.vfat -F 32 /dev/sdX1
#  Be very careful with the device name.)

# Mount the card; assume it's at /mnt/sd
sudo cp /tmp/pifw/{bootcode.bin,start.elf,fixup.dat} /mnt/sd/
sudo cp kernel8.img /mnt/sd/

cat <<EOF | sudo tee /mnt/sd/config.txt
arm_64bit=1
enable_uart=1
core_freq=250
EOF

sync
sudo umount /mnt/sd
```

## Three-card strategy (per cortex journal)

The plan from the cortex session journal:

- **Card A** — stable: known-working kernel; minimal boot files only.
  Used to bring the Pi up if anything goes wrong with B or C.
- **Card B** — development: latest kernel, swapped in/out frequently.
- **Card C** — persistence target: separate from boot. Once EMMC R/W
  works, this is the card we read/write user data on. Could be the
  same card as B with a partitioned layout (small FAT32 boot + large
  ext-style data partition the kernel manages).

For the first hardware test only Card A matters — boot the kernel,
watch UART, see if the EMMC driver finds the card.

## What to look for on first boot

UART output at 115200 8N1 (GPIO 14/15 + GND, USB-TTL adapter):

```
NEos — Raspberry Pi 3B/3B+

[cpu] caches on
[fb] display 800x480
[disk] SD card (EMMC), <M> MB          ← or (SDHOST)
[disk] FAT32 volume found; modules are saved to it
[modules] 173 loaded from the card
[idle] CPU sleeps between events
[boot] ready
```

In QEMU this same boot prints:
```
[emmc] CMD0 failed
[emmc] no card / init failed (expected in QEMU)
```

That's the QEMU failure mode — its `raspi3b` model doesn't fully emulate
the Arasan EMMC controller. Real hardware is the only way to verify.

## Diagnostic ladder for tomorrow

If the EMMC line says something other than "card up":

| Symptom                          | Likely cause                                  |
|----------------------------------|-----------------------------------------------|
| `[emmc] reset failed`            | Controller MMIO offset wrong, or GPIO not muxed |
| `[emmc] clock 400k failed`       | Internal clock didn't stabilize — divider wrong |
| `[emmc] CMD0 failed`             | Controller alive but card not responding (check seating) |
| `[emmc] CMD8 failed (pre-2.0 card?)` | Pre-SD-2.0 card; rare in 2025+              |
| `[emmc] CMD8 echo mismatch`      | Voltage / line-noise problem; card answering wrong |
| `[emmc] ACMD41 ready timeout`    | Card never finishes init; possibly damaged |
| `[emmc] CMD2/3/9 failed`         | State-machine bug in driver; check response codes |
| `[emmc] sector 0 read FAILED`    | Init worked but read path wrong; debug DAT lines |

Each step prints the failure point to UART. The earliest failing line
is the one to investigate first.

## Files to flash on Card A

After `make` in this tree:

- `kernel8.img` (the only file in this tree that goes on the card)

Plus the three firmware blobs from the raspberrypi/firmware repo and
a `config.txt`.

## Recovery: if the kernel doesn't boot at all

The Pi firmware itself prints to UART before our kernel runs. If you
see firmware output but no `NEos full desktop on bare-metal Pi 3B` banner,
the kernel didn't load. Check:

- File is named exactly `kernel8.img` (case matters on the firmware side)
- `arm_64bit=1` is in `config.txt`
- The FAT32 partition is the first partition on the card

If you see no UART output at all, check wiring (GPIO 14 = TX from Pi,
GPIO 15 = RX, must connect TX→RX cross). Try a `Hello world` UART sketch
to validate the cable before debugging the kernel.


## The MODULES folder

The kernel image contains no modules. They are ordinary `.nb` text files
in a `MODULES` folder on the card's FAT boot partition, next to
`kernel8.img`. A card needs both.

- At boot NEos loads every `.nb` file in `MODULES`. A module's name is
  the one in its `// name:` header, not the file name.
- A module is saved into its own file: code, data blocks and Cas10
  footer together.
- You can read, edit, add or delete these files on any computer. A new
  `.nb` file dropped into the folder is registered at the next boot (or
  at once with the terminal's `load <name>`).
- If an edited file stops the system from starting, fix or delete it on
  a computer. The originals are in `modules/` in the repository and in
  `dist/neos-sdcard.zip`.

FAT16 and FAT32 are supported. Files copied on with long names work
through the short alias the other system gave them; files NEos creates
itself have 8.3 names (`NOTES.NB`).

The serial log says what happened:

```
[disk] SD card, <size> MB
[disk] FAT32 volume found; modules are saved to it
[modules] 173 loaded from the card
```

`[modules] none found` means the folder is missing or empty, and
`[disk] no card` that the card could not be read; either way there is
nothing to run and the screen stays empty.

## Trying it in QEMU

```
make card                                     # build/card.img: kernel8.img + MODULES/
python3 tools/qemu/qemu_start.py              # boots build/card.img

mdir  -i build/card.img@@1M ::MODULES         # look at the card afterwards
mtype -i build/card.img@@1M ::MODULES/notes.nb
```

`make card` rebuilds the image from the repository, so what a run saved
on it is replaced. To keep a card between runs, copy it and pass
`--sd your.img`.
