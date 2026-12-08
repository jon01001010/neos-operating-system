# NEos session — EMMC driver

Pi 3B is arriving tomorrow. This session writes the BCM2837 EMMC driver
that the README's stub block has been hinting at for the whole project.

Tarball: **`neos-bm-pi3b-emmc.tar.gz`** (latest).

## What ships

A real `pi_block_init_emmc` implementation — replaces the stub that
returned -1. Comes up the SD card on real Pi 3B hardware: GPIO mux,
controller reset, SD identification state machine, 25 MHz 4-bit data
path, single-block read/write.

In numbers:
- New file: `pi_emmc.c`, ~430 LOC
- `pi_block.c` simplified — stub block removed
- `kernel_main.c` — wires the driver into boot, prints diagnostics
- Kernel grew from 749880 to 753464 bytes (+3.5 KB)

## Bring-up sequence

This is the SD Physical Layer Spec 2.0+ identification flow, lifted
into the BCM2837's Arasan SDHCI controller register set:

```
gpio_setup_sd       — GPIO 48-53 → ALT3 (SD interface), pull-ups on DAT/CMD
emmc_reset          — CONTROL1 SRST_HC, wait for self-clear
emmc_set_clock(400k)— SD clock to 400 kHz for ID phase
CMD0  GO_IDLE_STATE — put any card into idle
CMD8  SEND_IF_COND  — declare voltage 2.7-3.6V, pattern 0x1AA echo
ACMD41 (loop)       — poll OCR, request HCS=1, until busy clears
CMD2  ALL_SEND_CID  — get 128-bit CID
CMD3  SEND_RCA      — get card's relative address
CMD9  SEND_CSD      — get capacity (CSD v1 or v2 decode)
CMD7  SELECT_CARD   — addressed at our RCA, card → transfer state
ACMD6 SET_BUS_WIDTH — switch DAT to 4-bit (best-effort; some cards refuse)
emmc_set_clock(25M) — SD clock to 25 MHz now that ID is done
```

After that, `emmc_read_block(lba, buf)` and `emmc_write_block(lba,
buf)` work via PIO (no DMA — 128 reads/writes of 4 bytes each per
block). Plenty fast at ~12.5 MB/s sustained.

## What the new boot output looks like

On real Pi 3B, expect:

```
[probe] mailbox: ok
[fb] HDMI 640x400 at 0x...
[emmc] card up: 62333952 blocks (30436 MB)        ← 32 GB card
[emmc] sector 0: eb 3c 90 4d ... sig=55AA (MBR signature ok)
[fb] using blit-to-HDMI strategy ...
[shell] up
...
```

In QEMU (this session's verification environment), the same code path
produces:

```
[emmc] CMD0 failed
[emmc] no card / init failed (expected in QEMU)
```

QEMU's `raspi3b` machine doesn't model the Arasan EMMC controller's
register-level behavior — CMD0 fires but the response never comes
back. The driver fails cleanly via its timeout path, prints the
diagnostic, and the kernel continues boot. Photo: `emmc_qemu_boot.png`
shows a fully booted desktop with the EMMC failure logged but
otherwise normal operation.

This means **the driver code path is exercised in QEMU** (the
`pi_block_init_emmc` symbol is linked, the function runs, the GPIO/
reset/clock setup all execute) — we just can't validate the
SD-controller-specific bits in QEMU. That validation happens tomorrow.

## Diagnostic ladder

The driver prints a specific message for each early-failure point.
See `SD_CARD_SETUP.md` for the table mapping symptoms to causes.
TL;DR: "card up" line missing → look at the line that printed instead;
each step is its own checkpoint.

## What was deliberately NOT done

These are the things I considered and chose to defer:

- **DMA**. PIO works fine at the card speeds we're targeting. DMA
  matters for sustained throughput >50 MB/s; we're at 12.5 MB/s with
  4-bit at 25 MHz, well clear.
- **High-speed (50 MHz) and UHS-I (SDR50/104)**. Adds clock-tuning
  state; not needed for storing kilobytes of NB source per save.
- **Multi-block read/write (CMD18/CMD25)**. The block-loop in
  `emmc_block_read` does single-block at a time. Fine for v1; can
  upgrade later for sequential reads/writes if persist throughput
  becomes a bottleneck.
- **EMMC interrupt mode**. We poll the INTERRUPT register. With one
  card and one driver consumer, there's nothing else needing to run
  during a block transfer (~40 μs at 25 MHz / 4-bit). Polling is
  simpler and enough.
- **Card removal / hot-plug**. Card-detect signal exists on the
  controller (CONTROL2.SCD_PIN) but we ignore it. Pi 3B SD slot is
  not designed for hot-plug; assume the card stays put.

## What's wired but not yet used

The boot path probes the card and reads sector 0 to verify the data
path works. The `pi_block_dev disk` struct is populated. **It is not
yet plumbed into `host_persist`.** That's the next iteration: write
`pi_persist.c` that takes the `pi_block_dev` and exposes a key-value
interface backed by raw blocks (or a tiny FAT32, depending on whether
the card needs to remain readable from a host PC).

The `host_persist` driver has three backends today:
- MEMORY (default — non-persistent, used now)
- FILE (uses fopen/fread/fwrite — these go through picolibc / `_write`
  which only does UART; would need a hook)
- NULL (discards)

A clean addition: `HOST_PERSIST_BACKEND_BLOCK` that takes a
`pi_block_dev*` and stores key/value data in a simple log-structured
format. Hand that to `host_persist_register` and the existing
`host_persist_save` / `host_persist_load` NB externs start working
against the SD card with no module-side changes.

That's the plumbing next iteration.

## Verification done in this session

### QEMU

Built clean, booted to FRAME_READY, full desktop renders, EMMC code
path executed, failed cleanly at expected point, kernel continued
boot through full 21-app load. No regressions on any prior
functionality (terminal, tab completion, call command all still
work — see boot screenshot `emmc_qemu_boot.png` showing slot 5 = IDE
focused per the boot default, with all desktop windows present).

### What requires hardware

Everything from "card up" forward — the SD identification state
machine, capacity decode, block read, MBR signature check. None of
this is verifiable in QEMU. Tomorrow.

## Tree files

- `pi_emmc.c` (NEW — ~430 LOC, the driver)
- `pi_block.c` (modified — EMMC stub removed, pointer to new file)
- `pi_block.c.before-emmc` (backup of the stub state)
- `kernel_main.c` (modified — calls `pi_block_init_emmc` after FB init)
- `Makefile` (modified — `pi_emmc.o` added to `LOCAL_OBJS`)
- `SD_CARD_SETUP.md` (NEW — recipe for tomorrow's first boot)
- `emmc_qemu_boot.png` (this session's QEMU screenshot)
- `qemu_boot.log` (this session's full boot UART log)
- `SESSION_JOURNAL_emmc.md` (this file)

## Tomorrow's plan

1. Get bootcode.bin / start.elf / fixup.dat from raspberrypi/firmware.
2. Flash one of the three SD cards as Card A per `SD_CARD_SETUP.md`.
3. Plug USB-TTL into GPIO 14/15 + GND. 115200 8N1.
4. Power up the Pi.
5. Watch UART. Two outcomes:
   - **Best case**: `[emmc] card up: ... sig=55AA` — driver works, MBR
     signature confirms data path. Move to next iteration: wire
     `host_persist` to the block device.
   - **Failure case**: an `[emmc] ...` line short of "card up". Use
     the diagnostic ladder in `SD_CARD_SETUP.md` to identify which
     stage failed. Most likely culprits in order of probability:
     1. Clock divider math wrong for some specific card (`[emmc] CMD0
        failed` with a fresh card) — bump clock down to 200 kHz init,
        reduce divider step.
     2. ACMD41 timeout on slow cards — increase the 1000-iteration
        timeout to 10000 (the spec allows up to 1 second of init).
     3. CSD decode wrong on a particular SDHC class — print all four
        RESP words and dump to `cidcsd.log` for analysis.

## Pickup next session

1. ~~EMMC driver~~ ✓ (this session, tested QEMU only)
2. **EMMC validation on hardware** — tomorrow.
3. **`host_persist` BLOCK backend** — once #2 confirms the driver
   works, wire `host_persist_save`/`_load`/`_list`/`_delete` to the
   block device.
4. **Persistence design** — what NB sources / bytecode / user data
   actually gets persisted. Format-versioning, wear-leveling,
   corruption recovery.
5. **Three-card strategy** — once persist works, partition the cards
   per the cortex journal's plan (boot vs. data).

Plus the still-open items from prior journals:
- Tab phase 2 (command-name completion at col 0)
- argv-parsing extraction (DRY between terminal and repl)
- STR_VOID — distinguish void return from 0
- genesis_table.h regenerator
- Capability manifests + strict requires
