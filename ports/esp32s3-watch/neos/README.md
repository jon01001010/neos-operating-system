# NEos on the ESP32-S3 watch

NEos itself, not watch-os-v0 (the first starter, now attic/watch/): the repo's own kernel/, nb/ (parser,
bytecode, interpreter, checker), host/ (the host services), shell/
(the module loader) and fs/fat.c, compiled in place for the watch's
chip by components/neos_core. Nothing is copied.

components/neos_port is what the watch gives in place of the Pi:
- the clock (neos_port_time_us, esp_timer; host/host_time.c reads it
  on chips that are not ARM),
- restart and halt (esp_restart), the watchdog (to do: the task
  watchdog),
- "not here" answers for the Pi's mailbox, SD host and USB,
- no native compiler (nb/nb_native.c makes ARM code): every module
  runs in the interpreter, and the shell says so on load.

NEos's fixed tables are about 880 KB (shell_host.c 710 KB, host_plan
96, host_draw 40; the Pi has 1 GB): components/neos_core/linker.lf
puts them in the 8 MB PSRAM (CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY).
ramload should shrink them.

## Step 1 (2026-11-29): passed in QEMU
The kernel and shell start, three modules load from flash (math from
genesis, memgrow and watchhello from tests), calls go through the
kernel: memgrow's seven memory checks (42 = all pass), math's abs_i
and clamp_i, and watchhello calling math by name through the kernel
trampoline plus the clock (20). Free after: internal 147 KB, PSRAM
6036 KB.

Found on the way, fixed in shell/shell_host.c: a module with no
externs could not load where calloc(0) gives NULL (newlib does; glibc
and the Pi's libc do not).

## Step 2 (2026-11-29): passed in QEMU
The screen. The shell gets a canvas the panel's size (410x502, RGBA8
as on the Pi), host_draw paints into it, and the changed part goes to
the panel (components/neos_port/screen.c), as present() does on the
Pi. gfx_demo (NEos's graphics smoke test) paints; four canvas pixels
checked (yellow, red, green, blue: all right); the screenshot shows
the scene. A full screen took 957 ms in QEMU (its panel waits for a
window refresh every 16 rows); on the watch it is QSPI.
- QEMU: Espressif's virtual panel, 416 wide (it misreads other
  widths), 32-bit pixels through an internal buffer (it cannot read
  PSRAM). QEMU must run with a display (SDL; offscreen is fine).
- Watch: the CO5300 through the Waveshare board package's
  bsp_display_new only (no LVGL: NEos draws its own pixels), RGB565
  big-endian, areas rounded to even pixels (the panel's rule), 20 rows
  per QSPI transfer, the buffer reused only after the transfer ends.
  Builds (442 KB); not run yet: needs the watch.
Layout for the small screen is not code here: the screenfit module
(modules/shell/screenfit.nb, the person's design) flips the modules'
footer keys per screen size.

## Steps 3 and 4 (2026-11-30): the desktop and touch, passed in QEMU
- Modules: the neosfs partition (flash 0x310000, 6 MB) is a FAT16
  volume with a MODULES folder, made at build time from
  watch_modules.txt (tools/mkneosfs.py) and flashed with the firmware;
  components/neos_port/disk.c makes it the card (512-byte blocks over
  4 KB erased flash sectors), so shell_use_card loads it and footers
  are saved into it, as on the Pi. 18 modules, 4.6 MB of PSRAM.
- The loop (main/neos_main.c) is the Pi's: desktop_pump, the changed
  part to the panel, footers saved after 1.5 s without input,
  shell_change_run, then sleep until a touch or the pump's time.
- Touch (components/neos_port/input.c): the board package's touch chip;
  its interrupt wakes the loop (nothing read while untouched; every
  20 ms while a finger is down, or always if the interrupt line cannot
  be set). A touch is pointer press/move/release with host_pointer(4)
  = 2 (no cursor). QEMU: serial lines d X Y / m X Y / u
  (tools/neosq.sh touch; GAP=0.05 for a quick swipe).
- All allocations go to PSRAM (CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=0):
  with the 16 KB default the loader's small allocations filled the
  internal RAM after one module.
- The watch's look is screenfit's p410x502 profile: icon_scale 200 (6
  icons a page, 2 by 3: the person found more too small), no icons for
  the service modules, the clock open at start, big clock digits.
Tested in QEMU: home, swipes both ways (quick), tap opens, hold then
drag onto an icon makes folder1 (saved into flash). Not yet run on the
watch: the touch chip and its coordinates.

## The battery (2026-11-30)
- The board's AXP2101 power chip, on the board package's I2C bus with
  touch (components/neos_port/battery.c), READ ONLY: battery present,
  percent (the fuel gauge), voltage, charging, USB power. Registers
  from Lewis He's XPowersLib (MIT). Read only when asked; no timer.
- The port registers its own module "host_port" with host_battery(which)
  (main/neos_main.c, after shell_create; not the kernel). Modules use
  modules/shell/battery.nb: battery_status(0) percent or -1 no battery,
  (1) charging, (2) USB power; -1 when it cannot tell (QEMU, the Pi:
  there host_providers says no host_battery and it is never called).
- Boot log: "port: battery: chip found, battery 3.92 V 78%, charging,
  USB power" (or "no battery", or "no answer from 0x34"), then
  "battery_status: ..." as the module answers. QEMU: unknown, -1.

## The TF card (2026-11-30)
- With a TF (microSD) card in, holding a FAT16/FAT32 volume (MBR with
  one partition, or none) with a MODULES folder that has files in it,
  NEos uses the card instead of the neosfs flash: modules load from it
  and footers are saved into it. Otherwise (no card, exFAT, no MODULES)
  the flash as before. Boot log: "[card] TF card, N MB (FAT32)" or
  "[card] flash (neosfs), FAT16 volume".
- components/neos_port/sdcard.c: raw sectors through ESP-IDF's SDMMC
  host (sdmmc_card_init, sdmmc_read/write_sectors), not esp_vfs_fat:
  fs/fat.c does the FAT and finds the MBR partition, as on the Pi.
  Pins from the board package (BSP_SD_CLK 2, BSP_SD_CMD 1, BSP_SD_D0 3),
  1 bit wide as its bsp_sdcard_mount sets it up; 20 MHz (the default).
  Buffers outside internal RAM go through a 4 KB internal DMA buffer.
- Filling the card: copy a MODULES folder to the card's top level. A
  ready one is dist/watch/tfcard/MODULES; make it again (from
  watch_modules.txt) with
      python3 ports/esp32s3-watch/neos/tools/mkneosfs.py --dir dist/watch/tfcard
- QEMU: Espressif's QEMU has an SD card for the ESP32-S3: give an image
  with SD=card.img tools/neosq.sh start ... (its size a power of 2).
  Tested there with a 64 MB image, MBR + FAT32 + MODULES: 22 modules
  loaded from it, footers saved back (fsck clean); without an image the
  probe gives up at once and the flash is used. Not yet run on the watch.
- The watch says why (2026-12-02; on the watch the card was not taken
  and nothing said so): main/neos_main.c puts what it found into words
  (host_card_status; the SD inspector's top lines, sysinfo's "card"
  row, the log's "[card]" line): no card answered (the ESP-IDF error);
  the card's name, size and clock; fs/fat.c's fat_why (not formatted,
  exFAT, NTFS, GPT without FAT, the partition types); no MODULES folder
  (and what the top has); MODULES without .nb files; in use. A card
  with a FAT volume stays mounted beside the flash: the inspector has a
  button per volume ([ flash ] [ TF card ]), the shell reaches volume N
  as folder "N:DIR". sdcard.c turns on the internal pull-ups and tries
  up to four times (20 MHz, again after 250 ms, 5 MHz, 400 kHz), each
  needing sector 0 to read. fat_mount takes a GPT too (a Mac's GUID
  map). Waveshare's board: no power switch for the slot (its examples
  leave the AXP2101 rails alone; the slot is on 3.3 V), CS/D3 is GPIO17
  (a 10k pull-up by the slot, as the schematic's text reads; left
  alone in 1-bit SD mode, as Waveshare's own examples do).
  Watch QEMU: no card; FAT32 + MODULES (used, examples run from it);
  FAT32 without MODULES (flash used, the card browsable); exFAT; GPT.

## Sending a module to the watch (2026-11-30)
A module travels as its text over wifi and is compiled on the watch.
- The watch: the receive window (modules/shell/receive.nb; its comment
  says why it is safe). Open it and the watch listens on port 7457; it
  shows a pairing code (12 letters and digits, about 60 bits, made with
  the hardware RNG the first time, kept in its footer; "new code"
  makes another), the watch's address and what happens. It listens only
  while the window is open and shown: main/port_net.c (the port's
  module "espnet": net_listen/accept/read/write/close/addr and
  host_random, over lwIP sockets, never blocking) closes the listener
  by itself 5 s after the window stops asking. While the window is open
  the screen dims but does not go off (power.nb's power_hold), since a
  screen that is off runs no window.
- The sender: on the Pi, modules/shell/send.nb, in the terminal:
      call send_pair "ABCD EFGH JKMN"       (once: the code as shown)
      call send_module "todo" "192.168.1.50"
  From a computer: python3 tools/sendmod.py --code CODE FILE.nb ADDRESS
- The protocol: the watch sends "NEO1" and a fresh 16-byte nonce; the
  sender sends pieces of at most 3072 bytes, each with
  HMAC-SHA1(code, nonce || piece number || piece), then an end message
  with the total, the count and their HMAC (crypto.nb's HMAC, constant-
  time compare). Any bad MAC, a missing or changed piece, an old
  (replayed) transfer: refused, nothing loaded. A good one is loaded as
  the forge's SAVE (host_load_source: the system's, written to
  MODULES/); like SAVE it may not replace one of the system's modules.
  At most 64 KB (host_load_source took 16 KB before; now 64 KB).
- QEMU: no wifi, so the QEMU build has the OpenCores Ethernet MAC
  (CONFIG_ETH_USE_OPENETH): the first net_listen starts it with DHCP
  from QEMU's user network (10.0.2.15, shown in the window).
      NET=1 tools/neosq.sh start BUILD OUT    (forwards 127.0.0.1:7457)
      python3 tools/sendmod.py --code CODE modules/shell/todo.nb 127.0.0.1
  Tested there (2026-11-30): todo (2 pieces), files (5) and browser
  (47 KB, 16 pieces) received, loaded, opened, and loaded again from
  the flash after a restart (KEEP=1 keeps the flash as it was); refused,
  nothing loaded: a wrong code, a changed piece (--tamper 1), a recorded
  transfer played again (--record, --replay), wifi.nb (a system
  module), 70 KB; after "new code" the old code is refused. make check
  runs send.nb against receive.nb (tests/test_sendmod.c), and a
  transfer made by sendmod.py, so both senders agree.
- Found on the way: crypto.nb's SHA-1 was wrong on the watch: the NB
  parser read 0xEFCDAB89 with strtol, which stops at 0x7FFFFFFF where
  long is 32 bits. Now strtoll (nb/nb_parse.c); any module with such a
  constant was affected on the watch, none on the Pi.
- Not yet on the watch itself: the wifi radio's sockets, the Pi end to
  end (QEMU's Pi has no network).

## Build and run
The watch:
    . /root/esp/esp-idf/export.sh
    idf.py -B /root/esp/build-neos-watch -D SDKCONFIG=/root/esp/sdkconfig.neos-watch build
    idf.py -B /root/esp/build-neos-watch -D SDKCONFIG=/root/esp/sdkconfig.neos-watch -p PORT flash monitor
QEMU:
    idf.py -B /root/esp/build-neos -D SDKCONFIG=/root/esp/sdkconfig.neos-qemu \
        -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.qemu" build
    cd /root/esp/build-neos
    python -m esptool --chip esp32s3 merge_bin --fill-flash-size 16MB \
        -o qemu_flash.bin @flash_args
    qemu-system-xtensa -M esp32s3 -m 8M \
        -drive file=qemu_flash.bin,if=mtd,format=raw \
        -drive file=qemu_efuse.bin,if=none,format=raw,id=efuse \
        -global driver=nvram.esp32s3.efuse,property=drive,value=efuse \
        -global driver=timer.esp32s3.timg,property=wdt_disable,value=true \
        -global driver=ssi_psram,property=is_octal,value=true \
        -display sdl -monitor unix:mon.sock,server,nowait -serial file:serial.log
(SDL_VIDEODRIVER=offscreen for no window; screenshots: "screendump
x.ppm" on mon.sock. qemu_efuse.bin: 1 KB of zeros.)
tools/neosq.sh does all of that (start/touch/snap/stop); NET=1 adds the
network (open_eth) with the receive window's port forwarded.

## Next
3. The shell's desktop at 410x502 with the modules the watch needs,
   and screenfit's 410x502 profile (what opens, places, sizes).
4. Touch as pointer and keys; modules from the TF card (ramload).
   The touch driver sets host_pointer_state[4] = 2 (a touch): the
   pointer module then gives a blank shape and no cursor is drawn.
