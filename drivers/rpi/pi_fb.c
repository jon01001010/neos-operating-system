// pi_fb.c — Pi 3B HDMI framebuffer via mailbox property tags.
//
// The classic mailbox sequence to get a framebuffer:
//   tag 0x00048003: set physical W/H
//   tag 0x00048004: set virtual  W/H
//   tag 0x00048005: set depth (32 bpp)
//   tag 0x00048006: set pixel order (1 = RGB, 0 = BGR)
//   tag 0x00040001: allocate framebuffer (alignment 16, returns base+size)
//   tag 0x00040008: get pitch (bytes per row)

#include "pi_fb.h"
#include "pi_mailbox.h"
#include <stddef.h>
#include <string.h>

/* The border the firmware leaves around the picture on HDMI (overscan).
 * Reads it into *before (top, bottom, left, right) and sets it to zero,
 * so the picture reaches the edges whatever config.txt says. Returns 0
 * if the firmware took the request. Called before the framebuffer is
 * allocated, as a request of its own so a firmware without it changes
 * nothing else. */
int pi_fb_no_overscan(uint32_t before[4]) {
    static volatile uint32_t __attribute__((aligned(16))) q[12];
    q[0] = 10 * 4; q[1] = 0;
    q[2] = 0x0004000A; q[3] = 16; q[4] = 0; q[5] = q[6] = q[7] = q[8] = 0;
    q[9] = 0;
    if (mbox_call(q) == 0 && before) {
        before[0] = q[5]; before[1] = q[6]; before[2] = q[7]; before[3] = q[8];
    }
    q[0] = 10 * 4; q[1] = 0;
    q[2] = 0x0004800A; q[3] = 16; q[4] = 0; q[5] = q[6] = q[7] = q[8] = 0;
    q[9] = 0;
    return mbox_call(q);
}

/* The screen's own preferred resolution, from its EDID (the description
 * an HDMI screen sends of itself): the first detailed timing of block 0.
 * Returns 0 and fills *w, *h, or -1 if there is no EDID. */
int pi_fb_edid_size(int* w, int* h) {
    static volatile uint32_t __attribute__((aligned(16))) q[40];
    q[0] = 40 * 4; q[1] = 0;
    q[2] = 0x00030020; q[3] = 136; q[4] = 0;
    q[5] = 0;                                 /* block number */
    for (int i = 6; i < 39; i++) q[i] = 0;
    q[39] = 0;
    if (mbox_call(q) != 0 || q[6] != 0) return -1;      /* status 0 = ok */
    const volatile uint8_t* e = (const volatile uint8_t*)&q[7];
    if (e[0] != 0x00 || e[1] != 0xFF || e[7] != 0x00) return -1;  /* EDID header */
    const volatile uint8_t* d = e + 54;       /* first detailed timing */
    if (d[0] == 0 && d[1] == 0) return -1;    /* not a timing descriptor */
    int hw = d[2] | ((d[4] & 0xF0) << 4);
    int vh = d[5] | ((d[7] & 0xF0) << 4);
    if (hw < 320 || vh < 200 || hw > 4096 || vh > 4096) return -1;
    *w = hw; *h = vh;
    return 0;
}

/* Ask the firmware what size the attached display is (0 if unknown). */
int pi_fb_display_size(int* w, int* h) {
    static volatile uint32_t __attribute__((aligned(16))) q[8];
    q[0] = 8 * 4; q[1] = 0;
    q[2] = 0x00040003; q[3] = 8; q[4] = 0; q[5] = 0; q[6] = 0;
    q[7] = 0;
    if (mbox_call(q) != 0) return -1;
    if (q[5] < 320 || q[6] < 200 || q[5] > 4096 || q[6] > 4096) return -1;
    *w = (int)q[5]; *h = (int)q[6];
    return 0;
}

int pi_fb_init(pi_fb* out, int width, int height) {
    if (!out) return -1;

    static volatile uint32_t __attribute__((aligned(16))) m[36];
    int i = 0;
    m[i++] = 0;                   /* total size — fill in last */
    m[i++] = 0;                   /* REQUEST */

    m[i++] = 0x00048003; m[i++] = 8; m[i++] = 0;
    m[i++] = (uint32_t)width;  m[i++] = (uint32_t)height;        /* phys w/h */

    m[i++] = 0x00048004; m[i++] = 8; m[i++] = 0;
    m[i++] = (uint32_t)width;  m[i++] = (uint32_t)height;        /* virt w/h */

    m[i++] = 0x00048005; m[i++] = 4; m[i++] = 0;
    m[i++] = 32;                                                  /* depth */

    m[i++] = 0x00048006; m[i++] = 4; m[i++] = 0;
    m[i++] = 1;                                                   /* RGB order */

    int alloc_idx = i;
    m[i++] = 0x00040001; m[i++] = 8; m[i++] = 0;
    m[i++] = 16;          /* request alignment 16 */
    m[i++] = 0;           /* response: size */

    int pitch_idx = i;
    m[i++] = 0x00040008; m[i++] = 4; m[i++] = 0;
    m[i++] = 0;           /* response: pitch */

    m[i++] = 0;           /* end tag */
    m[0] = (uint32_t)(i * 4);

    if (mbox_call(m) != 0) return -1;

    /* Bus address comes back in the alloc tag's first response slot.
     * Mask off the VC alias bits to get the ARM physical address. */
    uint32_t bus_addr = m[alloc_idx + 3];
    uint32_t fb_size  = m[alloc_idx + 4];
    uint32_t pitch    = m[pitch_idx + 3];

    if (!bus_addr || !fb_size) return -1;

    out->pixels  = (uint8_t*)(uintptr_t)(bus_addr & 0x3FFFFFFFu);
    /* The firmware answers with the size it really set. */
    int got_w = (int)m[5], got_h = (int)m[6];
    if (got_w >= 320 && got_h >= 200) { width = got_w; height = got_h; }
    if (!pitch) pitch = (uint32_t)width * 4;
    out->virt_w  = (int)m[10];
    out->virt_h  = (int)m[11];
    out->width   = width;
    out->height  = height;
    out->pitch   = (int)pitch;
    out->size    = (int)fb_size;
    out->is_bgra = 0;     /* we asked for RGB; some firmwares ignore this */

    return 0;
}

/* What the firmware has set now: physical (the picture sent to the
 * screen) and virtual (the framebuffer in memory) size. */
int pi_fb_query(int* phys_w, int* phys_h, int* virt_w, int* virt_h) {
    static volatile uint32_t __attribute__((aligned(16))) q[14];
    q[0] = 14 * 4; q[1] = 0;
    q[2] = 0x00040003; q[3] = 8; q[4] = 0; q[5] = 0; q[6] = 0;
    q[7] = 0x00040004; q[8] = 8; q[9] = 0; q[10] = 0; q[11] = 0;
    q[12] = 0; q[13] = 0;
    if (mbox_call(q) != 0) return -1;
    *phys_w = (int)q[5]; *phys_h = (int)q[6];
    *virt_w = (int)q[10]; *virt_h = (int)q[11];
    return 0;
}
