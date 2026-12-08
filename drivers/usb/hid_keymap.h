#ifndef HID_KEYMAP_H
#define HID_KEYMAP_H
/* Returns ASCII char for HID usage code + modifier byte, or 0
 * if the key has no ASCII mapping (e.g. F-keys, arrows). */
int hid_to_ascii(int hid_code, int modifier);
#endif
