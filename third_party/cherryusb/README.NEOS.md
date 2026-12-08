# CherryUSB (subset) in NEos

From https://github.com/cherry-embedded/CherryUSB, commit
`fd76ba101d829fff80272a2038c5caa89de9b42d` (2026-11-25). Apache-2.0, see
`LICENSE`.

Only the host side needed for a keyboard and mouse on the Pi 3's DWC2 controller:

| here | upstream |
|---|---|
| `common/` | `common/*.h` |
| `core/usbh_core.[ch]` | same |
| `class/hub/` | same |
| `class/hid/usbh_hid.[ch]`, `usb_hid.h` | same |
| `port/dwc2/usb_hc_dwc2.c`, `usb_dwc2_reg.h`, `usb_dwc2_param.h` | same |

Built only with `make CHERRYUSB=1`. The NEos side, in `drivers/usb_cherry/`,
is the config (`usb_config.h`) and one glue file (`neos_usb.c`). That file
holds a polled OS layer (no threads: waiting on a semaphore runs the
controller's interrupt handler), the DWC2 parameters, the USB power-on, and
the `pi_kbd_*` and `pi_mouse_*` functions the kernel already calls.

## Changes to upstream files

Each one is marked `NEos:` in the source.

1. `port/dwc2/usb_hc_dwc2.c`, `dwc2_chan_transfer`: the DMA address goes
   through `usb_ramaddr2phyaddr()`. On the Pi the controller sees RAM through
   the VideoCore bus, at the 0xC0000000 alias.
2. `port/dwc2/usb_hc_dwc2.c`, OUT channel complete: the length sent is the
   length programmed (`chan->xferlen`). Upstream works it out from what the
   core leaves in HCTSIZ. QEMU leaves different values there (XFRSIZ 0, and
   PKTCNT 1 after a zero-length packet). A SETUP then counted as 0 bytes and
   every control transfer failed with -12.
3. `class/hub/usbh_hub.c`, `parse_hub_descriptor`: accept any length of 7
   or more. A hub descriptor is 7 bytes plus two port bitmaps that grow with
   the port count. QEMU's 8-port hub sends 10 bytes; upstream wanted exactly 9.

## Tested

QEMU 8.2.2 `raspi3b`, `-usb -device usb-kbd`. The keyboard sits behind
QEMU's hub. It enumerates (hub 0409:55aa, then keyboard 0627:0001), the
boot-protocol reports arrive, and typed text reaches the terminal.

Not yet tried on a real Pi 3B+, where the LAN7515 hub is on the root port.

2026-11-28, the mouse too: QEMU 8.2.2 `raspi3b` with `-usb -device usb-kbd
-device usb-mouse` (NEOS_USB_KBD=1 NEOS_USB_MOUSE=1 for tools/qemu/
qemu_start.py), both behind QEMU's hub. Keys from the monitor (`sendkey`)
run terminal commands; `mouse_move` moves the pointer and `mouse_button`
clicks (a taskbar button focuses its window); 1650 keys in a burst all
arrive with no errors. Still not tried on a real Pi.
