// pi_fb.h — VideoCore-backed HDMI framebuffer.
//
// pi_fb_init() asks the GPU to set a video mode and allocate a
// framebuffer of the requested dimensions. The returned pointer is a
// 32-bpp surface (RGBA-ish; see note) we can hand to host_draw as
// cfg.pixels — the rasterizer writes straight to HDMI output.
//
// Note on byte order: VideoCore reports BGRA on Pi 3B with the default
// firmware. host_draw writes RGBA. For the smoke test we either accept
// the channel swap (red/blue look swapped) or call pi_fb_set_rgb_order().
#ifndef PI_FB_H
#define PI_FB_H

#include <stdint.h>

typedef struct {
    uint8_t* pixels;        /* mapped buffer, host_draw-compatible RGBA layout */
    int      width;
    int      height;
    int      pitch;         /* bytes per row (>= width*4) */
    int      size;          /* total bytes */
    int      is_bgra;       /* 1 if firmware returned BGRA channel order */
    int      virt_w, virt_h; /* virtual size the firmware set */
} pi_fb;

/* Allocate framebuffer at given resolution. 0 on success, -1 on failure
 * (mailbox call failed, no display, or refused mode). */
int pi_fb_init(pi_fb* out, int width, int height);

int pi_fb_display_size(int* w, int* h);

int pi_fb_no_overscan(uint32_t before[4]);

int pi_fb_edid_size(int* w, int* h);

/* What the firmware has set now (physical = sent to the screen). */
int pi_fb_query(int* phys_w, int* phys_h, int* virt_w, int* virt_h);

#endif
