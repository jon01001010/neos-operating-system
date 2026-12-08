/* usb_config.h — CherryUSB settings for NEos (host only, DWC2 on the Pi 3).
 *
 * Based on CherryUSB's
 * cherryusb_config_template.h; only the host part is kept.
 */
#ifndef CHERRYUSB_CONFIG_H
#define CHERRYUSB_CONFIG_H

#include <stdio.h>

#define CONFIG_USB_PRINTF(...) printf(__VA_ARGS__)

#ifndef CONFIG_USB_DBG_LEVEL
#define CONFIG_USB_DBG_LEVEL USB_DBG_INFO
#endif

/* The A53 caches are on; the controller reads and writes memory itself. */
#define CONFIG_USB_DCACHE_ENABLE
#define CONFIG_USB_ALIGN_SIZE 64

/* No uncached section: buffers are cleaned and invalidated instead. */
#define USB_NOCACHE_RAM_SECTION

/* picolibc's memcpy is fine; keep CherryUSB's byte copy out. */
#define CONFIG_USB_MEMCPY_DISABLE

/* ---------------- host stack ---------------- */
#define CONFIG_USBHOST_MAX_RHPORTS          1
#define CONFIG_USBHOST_MAX_EXTHUBS          2   /* the 3B+ has a hub (LAN7515) on the root port */
#define CONFIG_USBHOST_MAX_EHPORTS          8
#define CONFIG_USBHOST_MAX_INTERFACES       8
#define CONFIG_USBHOST_MAX_INTF_ALTSETTINGS 2
#define CONFIG_USBHOST_MAX_ENDPOINTS        4

#define CONFIG_USBHOST_MAX_HID_CLASS     4

#define CONFIG_USBHOST_DEV_NAMELEN 16

#define CONFIG_USBHOST_PSC_PRIO      0
#define CONFIG_USBHOST_PSC_STACKSIZE 0

#define CONFIG_USBHOST_REQUEST_BUFFER_LEN       512
#define CONFIG_USBHOST_CONTROL_TRANSFER_TIMEOUT 500

#define CONFIG_USBHOST_MAX_BUS 1

/* The controller sees memory through the VideoCore bus; 0xC0000000 is
 * the uncached alias of RAM there (QEMU maps the same alias). */
#define usb_ramaddr2phyaddr(addr) ((uintptr_t)(addr) | 0xC0000000u)
#define usb_phyaddr2ramaddr(addr) ((uintptr_t)(addr) & 0x3FFFFFFFu)

#endif
