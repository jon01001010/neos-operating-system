#pragma once
#include <stdint.h>

/* The watch's screen for NEos. NEos draws into the shell's canvas
 * (RGBA8, as on the Pi); the port copies the changed part to the panel. */
int  neos_port_screen_init(int *w, int *h);   /* 0 = ok; the size */
void neos_port_screen_put(int x0, int y0, int x1, int y1,
                          const uint8_t *rgba, int stride_px);
void neos_port_screen_level(int pct);         /* brightness %, 0 = off */

/* The neosfs partition as the card (fs/fat.c's block device). */
#include "pi_block.h"
int  neos_port_disk(pi_block_dev *out);
/* The TF (microSD) card, raw sectors (sdcard.c): 0 = a card answered
 * and its first sector was read. QEMU: a card only with an image
 * (tools/neosq.sh SD=card.img). _off lets the host go again. _info: what
 * happened, in words ("no card answered (ESP_ERR_TIMEOUT)", or the
 * card's name, size and clock). */
int  neos_port_sdcard(pi_block_dev *out);
void neos_port_sdcard_off(void);
const char* neos_port_sdcard_info(void);

/* Touch as the pointer (a touch: no cursor). */
void neos_port_input_init(void);
void neos_port_input_wait(int ms);   /* sleep up to ms; read touch */
int  neos_port_input_took(void);     /* 1 if input came since last asked */
int  neos_port_touch_down(void);
void neos_port_input_mute(int on);  /* 1: touches only wake (no taps) */

/* The battery, from the power chip (AXP2101), read only, when asked:
 *   which 0  percent 0..100, -1 no battery fitted
 *         1  charging 0/1
 *         2  on USB power 0/1
 *         3  battery voltage in mV, -1 no battery
 * -1 for any when the chip did not answer (and always in QEMU). */
int  neos_port_battery(int which);
void neos_port_battery_log(void);    /* one boot line: what it read */
