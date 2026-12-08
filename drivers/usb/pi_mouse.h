// pi_mouse.h — USB mouse driver interface.
//
// Backed by the same LdB rpi-usb stack pi_kbd uses. A USB mouse is
// just an HID device with interface protocol byte = 2 (vs 1 for
// keyboard); LdB's IsMouse() recognises it.
//
// PROTOCOL MODEL (changed in the wheel-B work — see
// SESSION_JOURNAL_mouse_wheel_B.md):
//
// USB HID mice support two low-level protocols:
//
//   * Boot protocol — a fixed 3-4 byte report the BIOS uses:
//       byte 0: buttons   (bit 0=left, 1=right, 2=middle, ...)
//       byte 1: dx        (signed 8-bit, +right)
//       byte 2: dy        (signed 8-bit, +down)
//       byte 3: wheel     (signed 8-bit, optional; +up)
//     Simple, but the wheel byte is only reliably present and
//     correctly placed on a true 3-button-plus-wheel boot mouse.
//
//   * Report protocol — the device's native layout, described by
//     its HID *report descriptor*. Modern mice use packed layouts
//     (often 12-bit X/Y) and place the wheel at a device-specific
//     bit offset. To read it we fetch the report descriptor with
//     HIDReadDescriptor() and parse it to learn each field's
//     (bit offset, bit width).
//
// This driver attempts report protocol first: it parses the
// descriptor into a mouse_layout and reads buttons/x/y/wheel at the
// parsed bit offsets. If anything in that path fails (SetProtocol
// refused, descriptor unreadable, parse finds no X/Y), it falls
// back to boot protocol with a fixed boot-protocol layout. Either
// way the rest of the driver consumes a mouse_layout, so the poll
// path is identical.
//
// We accumulate dx/dy into absolute (x, y) clamped to the configured
// viewport. Caller passes viewport size on init or via the setter.
//
// Implemented by drivers/usb_cherry/neos_usb.c (CherryUSB); the first
// one, on LdB's driver (MIT), is in attic/ldb-usb/.
#ifndef PI_MOUSE_H
#define PI_MOUSE_H

#include <stdint.h>

/* Which protocol the active layout was derived from. Exposed via
 * pi_mouse_layout_info() so the kernel can log it at boot. */
enum pi_mouse_proto {
    PI_MOUSE_PROTO_NONE = 0,   /* no mouse / not yet enumerated */
    PI_MOUSE_PROTO_BOOT = 1,   /* boot protocol, fixed layout (fallback) */
    PI_MOUSE_PROTO_REPORT = 2  /* report protocol, descriptor-parsed */
};

/* Bring up the USB stack (idempotent — shares it with pi_kbd) and
 * try to locate a mouse. Distinct return values:
 *    0  : stack up AND mouse located (ready to poll)
 *   -1  : UsbInitialise() failed — stack is dead, retry pointless
 *   -2  : stack up, no mouse found yet — call again later;
 *         pi_mouse_poll will keep rescanning so a hot-plug works.
 */
int pi_mouse_init(void);

/* Set the viewport size (width, height) used to clamp the cursor.
 * Cursor will not move outside [0, w) x [0, h). Safe to call any time;
 * cursor will be re-clamped on the next poll. Defaults: 800x600. */
void pi_mouse_set_viewport(int w, int h);

/* Drain pending mouse activity and update internal absolute (x, y) and
 * button state. Non-blocking. Returns:
 *    1  if a report was read (state may have changed)
 *    0  if nothing was read this call (no mouse, or no new report)
 *   -1  if the mouse stack is dead.
 *
 * Cheap to call every frame. Outputs are read via pi_mouse_state. */
int pi_mouse_poll(void);

/* Snapshot the current mouse state. Any pointer may be NULL.
 *   x, y:        absolute screen coords (clamped to viewport)
 *   buttons:     bitfield — bit 0=left, 1=right, 2=middle, 3=back, 4=fwd
 *   wheel_delta: accumulated wheel ticks since last clear (call
 *                pi_mouse_clear_wheel to consume). Positive = up.
 */
void pi_mouse_state(int* x, int* y, int* buttons, int* wheel_delta);

/* Reset accumulated wheel delta to 0. Caller convention: read with
 * pi_mouse_state, then clear. */
void pi_mouse_clear_wheel(void);

/* Drain accumulated press/release edge bits since last consume.
 * Each is a bitfield matching the buttons layout (bit 0=left, etc.).
 * After this call, both edges are reset to 0 — no event is dropped
 * between polls because edges OR-accumulate inside pi_mouse_poll.
 * Either pointer may be NULL. */
void pi_mouse_consume_edges(int* pressed, int* released);

/* Diagnostic snapshot — any pointer may be NULL.
 *   state:    0=untouched 1=stack-up-no-mouse 2=stack-failed 3=ready
 *   dev:      LdB device number of the mouse (0 if none)
 *   polls:    number of pi_mouse_poll calls
 *   reports_ok / reports_err: outcomes of HIDReadReport calls
 */
void pi_mouse_status(int* state, int* dev, uint32_t* polls,
                     uint32_t* reports_ok, uint32_t* reports_err);

/* Diagnostic snapshot of the parsed input-report layout — any
 * pointer may be NULL. Lets the kernel log, at boot, which protocol
 * won and where the wheel field landed (verification aid: QEMU
 * cannot deliver mouse input, so the boot log is the only signal
 * that the descriptor parse succeeded).
 *
 *   proto:        enum pi_mouse_proto (NONE/BOOT/REPORT)
 *   report_bytes: total input report length in bytes
 *   wheel_bit:    bit offset of the wheel field (-1 if none found)
 *   wheel_width:  bit width of the wheel field (0 if none found)
 */
void pi_mouse_layout_info(int* proto, int* report_bytes,
                          int* wheel_bit, int* wheel_width);


#endif
