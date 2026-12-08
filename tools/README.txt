NEos for Raspberry Pi 3B / 3B+
==============================

The zip is a whole card. On an empty FAT32 card, copy everything in
the neos-sdcard folder to the top of the card. The card then holds:
  bootcode.bin, start.elf, fixup.dat   the Pi's boot firmware
                     (start.elf and fixup.dat are a matched pair: they
                     must come from the same release, so copy both)
  config.txt         for the 10.1" 1024x600 HDMI screen, UART on, starts
                     kernel8.img; nothing to edit
  kernel8.img        NEos (one core, CherryUSB keyboard and mouse)
  kernel8-4core.img  the same on four cores, for testing
  update/            every module; moved into MODULES/ at the first start
  MODULES/           made at the first start; your modules live here
  FOREIGN/           only if you put modules from elsewhere there
Nothing else is needed (NEos uses no .dtb files or overlays).

Installing and updating are the same: unzip this over the card (copy
kernel8.img, kernel8-4core.img, config.txt and the update folder onto
it, replacing what is there).

There is no modules folder in this zip, so copying it overwrites none
of your module files. The modules come in the update folder. When NEos
starts it moves each file in update into modules:
  - a module you do not have yet is added as it is;
  - a module you have is merged into your file: the new code and the
    new settings arrive, and every setting and saved data you changed
    stays as you left it (a window you moved or resized, the clock's
    sides, your notes, your picture, your IDE source, the guard's
    trust table ...);
  - then it is deleted from update, so this happens once. After the
    first start the update folder is empty.
The serial log says what it did, one line per module:
  [update] clock: merged, kept x y sides
  [update] notes: new
A fresh card works the same: the modules folder is created from update.

How NEos knows what you changed: each module file ends with its
settings ("// key: value" lines). Whatever changes while NEos runs is
listed on the file's last line, "// changed: x y sides block:notes".
Files from before this version have no such line: at the first update
all their settings and data count as yours and are kept; settings the
update adds are given to them. To take a module's shipped settings
back, delete its file from modules and copy it into update again.

Note for cards set up with an earlier zip: their modules folder is
kept and merged as above; you no longer need to delete it.

To give Claude a key: a text file CLAUDE.KEY with the key (one line)
at the top of the card; it is read at the next start and deleted. The
key is kept in the agent's module (claudeapi) and never shown; the
terminal says "key taken from the card" and how many characters at
the next agent line (agent info, or a message with >).

kernel8.elf is the same kernel with symbols, for debugging. The Pi does
not need it.

The kernel image contains no modules. Every module is a .nb text file
in the modules folder; each is compiled when the system starts, and
each saves its own parameters and data back into its own file.

What this build does at start, matching the kernel that already runs on
your board:
  - drops from EL2 to EL1, sets up the serial port on GPIO 14/15
    (115200 8N1), turns on the MMU and caches
  - asks the firmware for the display size and uses it (800x480 on the
    7" DSI panel; falls back to 800x480)
  - uses the same SD, mailbox and USB keyboard drivers as that kernel
  - powers the SD slot through the firmware, then tries the EMMC
    controller and, if that does not read the card, SDHOST

Serial log on a good start:
  [cpu] caches on
  [fb] display 800x480
  [disk] SD card (EMMC or SDHOST), N MB
  [update] ... (only when the update folder has files)
  [modules] 220 loaded from the card
  [boot] ready

Keyboard: a USB keyboard (plug in any time) or the serial line.
Mouse: a USB mouse (plug in any time). Click a window to bring it to
the front, drag its title bar to move it, click the x to close it, click
a desktop icon to open it, click a taskbar button to switch, click NEos
for the module menu, wheel to scroll. The pointer's shape is the data
block in modules/pointer.nb.

Keys: Ctrl-L module menu, Ctrl-P desktop icons,
Ctrl-N next window, Ctrl-W close, Ctrl-E move/resize, Ctrl-O parameters,
Ctrl-S source, Ctrl-U / Ctrl-F scroll.


USB keyboard and mouse: kernel8.img reads them with CherryUSB, the usual
way (each device's interrupt endpoint). The older LdB build
(kernel8-ldb.img) is no longer made: if an older zip left it on the
card, it can be deleted.

Cores: kernel8.img runs on one core ("[cpu] 1 core" in the serial log).
The "freeze" that made us go back to one core was USB dying, not the
cores. kernel8-4core.img is the same system (CherryUSB) on every core:
to try it, copy it over kernel8.img (rename it), and tell what was
running if it freezes.

SD CARD CONTROLLER
The card is read through the SDHOST controller, so the other one (EMMC)
is free for the Pi's wifi chip. If NEos ever stops booting after an
update (only a pointer, no desktop), put a file named cmdline.txt next to
kernel8.img on the card, containing the one line

    sd=emmc

and the card is read through EMMC as before. Delete the file to go back.
