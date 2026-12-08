/* host_draw_blend.h — the drawing service's alpha blend, without a division.
 *
 * A canvas pixel is one little-endian 32-bit word: red in the low byte,
 * then green, blue and alpha (the bytes r g b a in memory). Blending
 * source colour c over canvas colour d with alpha a gives, per channel,
 *
 *     (c*a + d*(255-a)) / 255
 *
 * and alpha 255. Here red and blue are worked out together, one in each
 * 16-bit half of a word (c*a + d*(255-a) is at most 65025, so the halves
 * never carry into each other), and x / 255 is (x + 1 + (x >> 8)) >> 8,
 * which is exact for 0 <= x <= 65025 (tests/test_draw.c checks every
 * input). hd_blend4 does four pixels at a time the same way. */
#ifndef HOST_DRAW_BLEND_H
#define HOST_DRAW_BLEND_H

#include <stdint.h>

/* x / 255 in each 16-bit half of x, each half at most 65025 */
static inline uint32_t hd_div255x2(uint32_t x) {
    return ((x + 0x00010001u + ((x >> 8) & 0x00ff00ffu)) >> 8) & 0x00ff00ffu;
}

/* the canvas pixel dst with the source blended over it: src_rb is
 * (r | b << 16) * a, src_g is g * a and ia is 255 - a */
static inline uint32_t hd_blend(uint32_t dst, uint32_t src_rb, uint32_t src_g, uint32_t ia) {
    uint32_t rb = (dst & 0x00ff00ffu) * ia + src_rb;
    uint32_t g  = ((dst >> 8) & 0xffu) * ia + src_g;
    return hd_div255x2(rb) | (hd_div255x2(g) << 8) | 0xff000000u;
}

/* four pixels in a vector (GCC vector extensions: NEON on the Pi) */
typedef uint32_t hd_v4 __attribute__((vector_size(16), may_alias, aligned(4)));

/* hd_blend for four pixels at once, the same math in each lane */
static inline hd_v4 hd_blend4(hd_v4 dst, uint32_t src_rb, uint32_t src_g, uint32_t ia) {
    hd_v4 rb = (dst & 0x00ff00ffu) * ia + src_rb;
    hd_v4 g  = ((dst >> 8) & 0xffu) * ia + src_g;
    rb = ((rb + 0x00010001u + ((rb >> 8) & 0x00ff00ffu)) >> 8) & 0x00ff00ffu;
    g  = ((g + 1u + (g >> 8)) >> 8) & 0xffu;
    return rb | g << 8 | 0xff000000u;
}

#endif
