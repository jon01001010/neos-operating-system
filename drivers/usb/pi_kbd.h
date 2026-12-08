// pi_kbd.h — USB keyboard driver interface.
//
// Implemented by drivers/usb_cherry/neos_usb.c (CherryUSB, reading the
// keyboard on its interrupt endpoint). The first implementation, on
// LdB's polled rpi-usb driver, is in attic/ldb-usb/.
#ifndef PI_KBD_H
#define PI_KBD_H

#include <stdint.h>

typedef struct {
    int  code;     /* USB HID usage ID (e.g. 0x04 for 'A') */
    int  down;     /* 1 = press, 0 = release */
} pi_kbd_event;

/* Bring up the USB stack and try to locate a keyboard.
 *
 * Return values are now distinct so callers can tell what happened:
 *    0  : stack up AND keyboard located (ready to poll)
 *   -1  : UsbInitialise() failed — stack is dead, retry pointless
 *   -2  : stack up, no keyboard found yet — call again later /
 *         pi_kbd_poll will keep rescanning
 *
 * Idempotent: safe to call repeatedly. UsbInitialise itself only runs
 * on the first call.
 */
int  pi_kbd_init(void);

/* Latest modifier byte from the most recent HID report
 * (0 if no keyboard / no reports yet). Bits per HID spec. */
int  pi_kbd_modifier(void);
/* The keyboard's lights: bit 0 Num Lock, 1 Caps Lock, 2 Scroll Lock (HID
 * output report). Best effort; does nothing where the driver cannot. */
void pi_kbd_set_leds(int leds);

/* The keys held in the last report: modifier byte, then six HID codes. */
void pi_kbd_held(uint8_t out[8]);

/* Drain up to max events into the buffer. Returns count drained.
 * Non-blocking. Returns 0 if no keyboard or no events pending. */
int  pi_kbd_poll(pi_kbd_event* out, int max);

/* Diagnostic snapshot — any pointer may be NULL.
 *   state:  0=untouched 1=stack-up-no-kbd 2=stack-failed 3=ready
 *   kbd_dev: LdB device number of the keyboard (0 if none)
 *   rescans: number of UsbCheckForChange + table scans done
 *   polls:   number of pi_kbd_poll calls reaching the report read
 *   report_ok / report_err: outcomes of HIDReadReport calls
 */
void pi_kbd_status(int* state, int* kbd_dev, uint32_t* rescans,
                   uint32_t* polls, uint32_t* report_ok,
                   uint32_t* report_err);

/* Describe the index-th device the USB stack knows (0-based), as
 * "kind<TAB>vendor:product" (hex ids). kind is one of root hub, hub,
 * keyboard, mouse, storage, other. Returns the text length, -1 past
 * the end. Only reads the stack's device table. */
int  pi_usb_describe(int index, char* out, int max);


#endif
