/* host_draw.h — native 2D drawing functions registered with the kernel.
 *
 * This is the C-side implementation of the live host's host_draw_*
 * canvas API. Same shape as host_log: a configurable backend behind
 * a uniform driver, registered as MODULE_DRIVER_INPROC.
 *
 * Backends:
 *
 *   HOST_DRAW_BACKEND_FRAMEBUFFER (default, always available)
 *     A pure-C software rasterizer over an RGBA8 pixel buffer the
 *     caller provides (or that the module allocates). The buffer can
 *     be saved as PPM/PNM directly via host_draw_save_ppm() — useful
 *     for headless tests, screenshot capture, and as the "actual
 *     rendering target" before forwarding to a window backend.
 *
 *   HOST_DRAW_BACKEND_NULL
 *     Drops every call. Useful for benchmarks where draw time
 *     shouldn't dominate measurements.
 *
 *   HOST_DRAW_BACKEND_SDL (compile with -DHOST_DRAW_USE_SDL)
 *     Forwards each call to SDL2 primitives in a real window.
 *     Compiled out by default to keep the module dependency-free.
 *
 * The 21 functions (matching the live host's extPC table param counts):
 *
 *   host_draw_clear(r, g, b)              — fill canvas with solid color
 *   host_draw_fill(r, g, b)               — set current fill RGB
 *   host_draw_alpha(a)                    — set current alpha (0-255)
 *   host_draw_hsl(h, s, l)                — set fill via HSL
 *   host_draw_stroke_color(r, g, b)       — set current stroke color
 *   host_draw_stroke(w)                   — set stroke line width
 *   host_draw_rect(x, y, w, h)            — filled rect
 *   host_draw_rect_stroke(x, y, w, h)     — outlined rect
 *   host_draw_rrect(x, y, w, h, r)        — filled rounded rect
 *   host_draw_circle(x, y, r)             — filled circle
 *   host_draw_circle_stroke(x, y, r)      — outlined circle
 *   host_draw_line(x1, y1, x2, y2)        — line with current stroke
 *   host_draw_tri(x1,y1,x2,y2,x3,y3)      — filled triangle
 *   host_draw_pixel(x, y)                 — single pixel with fill color
 *   host_draw_text(x, y, sz, value)       — int as decimal text
 *   host_draw_textnum(x, y, value)        — like host_draw_text w/ default sz
 *   host_draw_str(x, y, addr)             — string from app memory
 *   host_draw_font(sz)                    — set text size
 *   host_draw_width()  -> i32             — canvas width
 *   host_draw_height() -> i32             — canvas height
 *   host_draw_camera(x, y)                — camera offset (no-op for now)
 *
 * and more registered in host_draw.c (clip, origin, present, text_scale,
 * face, font_define, poly, clip_poly, pixels), among them
 *
 *   host_draw_rects(addr, n)              — n filled rects in one call:
 *       records of 5 i32 (x y w h rgb, rgb = r<<16|g<<8|b) in the
 *       caller's memory; each drawn as fill + rect would draw it, so the
 *       fill colour is the last record's afterwards
 */
#ifndef HOST_DRAW_H
#define HOST_DRAW_H

#include "kernel.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    HOST_DRAW_BACKEND_FRAMEBUFFER = 0,  /* default */
    HOST_DRAW_BACKEND_NULL        = 1,
    HOST_DRAW_BACKEND_SDL         = 2,  /* requires -DHOST_DRAW_USE_SDL */
} host_draw_backend;

/* Optional: bridge for reading from app linear memory (for host_draw_str). */
typedef int (*host_draw_mem_read)(void* user, uint32_t addr,
                                  uint8_t* buf, size_t max_len,
                                  size_t* out_len);

typedef struct {
    host_draw_backend backend;

    /* Framebuffer backend: caller may provide a buffer and dimensions.
     * If pixels is NULL, the module allocates width*height*4 bytes. */
    int               width;
    int               height;
    uint8_t*          pixels;         /* RGBA8 row-major; may be NULL */

    /* Optional memory reader for host_draw_str */
    host_draw_mem_read mem_read;
    void*              mem_user;

    /* SDL backend reserved opaque (window/renderer pointers). Unused
     * unless HOST_DRAW_USE_SDL is compiled in. */
    void*             sdl_window;
    void*             sdl_renderer;
} host_draw_config;

/* Whether the requested backend is compiled in. */
int host_draw_backend_available(host_draw_backend b);
const char* host_draw_backend_name(host_draw_backend b);

/* Register host_draw functions with a kernel under the given module name
 * (typically "host_draw"). Registers MODULE_DRIVER_INPROC with all 21
 * functions and marks ready. */
int host_draw_register(kernel_t* k, const char* module_name,
                       const host_draw_config* cfg);

/* Reconfigure (e.g., resize, swap backends) post-registration. */
int host_draw_reconfigure(const char* module_name,
                          const host_draw_config* cfg);

/* Tear down. */
void host_draw_shutdown(kernel_t* k, const char* module_name);

/* Direct pixel-buffer access (for the framebuffer backend) — useful for
 * tests and for forwarding to other backends. Returns NULL if the
 * module isn't using the framebuffer backend. */
const uint8_t* host_draw_pixels(const char* module_name);
int            host_draw_get_width (const char* module_name);
int            host_draw_get_height(const char* module_name);

/* Save the framebuffer as binary PPM (P6) — universally readable,
 * trivial to implement, no PNG dependency. Returns 0 on success. */
int host_draw_save_ppm(const char* module_name, const char* path);

/* 1 if a frame was presented since the last call (clears the flag). */
int host_draw_take_present(const char* module_name);

/* The part of the canvas drawn since the last call ([x0,x1) x [y0,y1)),
 * for copying only that to the screen; 0 if nothing was drawn. */
int host_draw_take_dirty(const char* module_name, int* x0, int* y0, int* x1, int* y1);

/* Drawing in posted calls (see host_draw.c): the kernel reports when a
 * posted call into `module` starts and ends; host_draw_replay draws the
 * module's last finished recording on the canvas of `draw_module`. */
void host_draw_post_event(const char* module, int finished);
void host_draw_replay(const char* draw_module, const char* module);

#ifdef __cplusplus
}
#endif
#endif
