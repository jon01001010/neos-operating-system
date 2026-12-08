/* host_draw.c — software rasterizer + driver registration. */

#include "host_draw.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "font_8x16.h"
#include "host_draw_blend.h"

/* ─── State (linked list keyed by module name) ────────────────────────── */

#define HD_POLY_MAX 24

typedef struct hd_state {
    char*             module_name;
    host_draw_config  cfg;
    int               owns_pixels;   /* 1 if we allocated cfg.pixels */
    /* Current paint state */
    uint8_t           fill_r, fill_g, fill_b, fill_a;
    uint8_t           stroke_r, stroke_g, stroke_b;
    int               stroke_w;
    int               font_sz;
    /* Compositor state: drawing is offset by (org_x, org_y) and limited
     * to the clip rectangle [clip_x0,clip_x1) x [clip_y0,clip_y1), both
     * in screen coordinates. present is set when a frame is ready. */
    int               org_x, org_y;
    int               clip_x0, clip_y0, clip_x1, clip_y1;
    /* An outer limit every clip stays inside (host_draw_limit): the
     * desktop repaints one window's area this way, whatever the code
     * drawing in it does with the clip. Off: the whole canvas. */
    int               lim_x0, lim_y0, lim_x1, lim_y1;
    /* What was drawn since the last frame was shown: only this part of
     * the canvas is copied to the screen (empty when x1 <= x0). */
    int               dirty_x0, dirty_y0, dirty_x1, dirty_y1;
    /* Optional polygon clip (convex, screen coordinates): drawing is
     * further limited to its inside. poly_n == 0 means none. */
    int               poly_n;
    int               poly_x[HD_POLY_MAX], poly_y[HD_POLY_MAX];
    int               present;
    int               text_scale;    /* glyphs are drawn this many times larger */
    int               face;          /* which font face text is drawn in */
    struct hd_state*  next;
    struct hd_entry*  entries;       /* one per registered function */
} hd_state;

static hd_state* g_states = NULL;

/* Font faces. Face 0 is the one built into the image; the others are
 * defined at run time by font modules (see modules/shell/fonts.nb). */
#define HD_FACES 16
static uint8_t g_faces[HD_FACES][FONT_COUNT][FONT_CELL_H];
static uint8_t g_face_ok[HD_FACES];

static hd_state* find_state(const char* nm) {
    if (!nm) return NULL;
    for (hd_state* s = g_states; s; s = s->next)
        if (!strcmp(s->module_name, nm)) return s;
    return NULL;
}

/* ─── Drawing from a posted call ──────────────────────────────────────────
 * The canvas belongs to core 0, and a module's drawing has to land while
 * the desktop paints its window (clip and origin set for it). The kernel
 * sends drawing calls made on another core to core 0 and waits, which
 * does just that for an ordinary call. A posted call (host_post:
 * the desktop does not wait for it) draws nothing: each drawing call is
 * recorded instead, with the bytes it reads from the module's memory
 * (a string, a block of pixels). When the posted call ends, its
 * recording becomes the module's last finished frame, and the desktop's
 * next post into the module plays it back on core 0, inside its paint.
 * All of this runs under the kernel lock. */

typedef struct hd_entry { native_fn fn; hd_state* s; } hd_entry;

typedef struct {
    native_fn fn;
    int       n;
    int32_t   a[6];
    int       blob_arg;          /* argument that is an address, or -1 */
    uint32_t  blob_off;
} rec_op;

typedef struct {
    rec_op*  ops;
    int      n_ops, cap_ops;
    uint8_t* blob;
    uint32_t blob_len, blob_cap;
} recording;

#define REC_SLOTS 16
static struct {
    char      name[48];
    recording building, done;
} g_rec[REC_SLOTS];

static int rec_slot(const char* module, int create) {
    for (int i = 0; i < REC_SLOTS; i++)
        if (g_rec[i].name[0] && !strcmp(g_rec[i].name, module)) return i;
    if (!create) return -1;
    for (int i = 0; i < REC_SLOTS; i++)
        if (!g_rec[i].name[0]) {
            snprintf(g_rec[i].name, sizeof g_rec[i].name, "%s", module);
            return i;
        }
    return -1;
}

static int rec_add(recording* r, native_fn fn, const wasm_val* args, int n,
                   int blob_arg, const uint8_t* bytes, uint32_t len) {
    if (r->n_ops == r->cap_ops) {
        int nc = r->cap_ops ? r->cap_ops * 2 : 64;
        rec_op* no = realloc(r->ops, sizeof(rec_op) * (size_t)nc);
        if (!no) return -1;
        r->ops = no; r->cap_ops = nc;
    }
    rec_op* op = &r->ops[r->n_ops];
    op->fn = fn;
    op->n = n > 6 ? 6 : n;
    for (int i = 0; i < op->n; i++) op->a[i] = args[i].v.i32;
    op->blob_arg = blob_arg;
    op->blob_off = r->blob_len;
    if (blob_arg >= 0) {
        if (r->blob_len + len > r->blob_cap) {
            uint32_t nc = r->blob_cap ? r->blob_cap : 4096;
            while (nc < r->blob_len + len) nc *= 2;
            uint8_t* nb = realloc(r->blob, nc);
            if (!nb) return -1;
            r->blob = nb; r->blob_cap = nc;
        }
        memcpy(r->blob + r->blob_len, bytes, len);
        r->blob_len += len;
    }
    r->n_ops++;
    return 0;
}

static int d_pixels(void* user, const wasm_val* args, int n_args, wasm_val* result);
static int d_str(void* user, const wasm_val* args, int n_args, wasm_val* result);
static int d_rects(void* user, const wasm_val* args, int n_args, wasm_val* result);

/* host_draw_rects reads at most this many records of 5 words */
#define HD_RECTS_MAX 4096

/* Record one drawing call made inside a posted call into `module`. */
static int record(hd_entry* en, const char* module, const wasm_val* args, int n) {
    int i = rec_slot(module, 1);
    if (i < 0) return K_OK;                       /* table full: not drawn */
    recording* r = &g_rec[i].building;
    hd_state* s = en->s;
    if (en->fn == d_pixels || en->fn == d_str || en->fn == d_rects) {
        int arg = en->fn == d_str ? 2 : 0;
        uint32_t len;
        if (en->fn == d_rects) {
            if (n != 2) return K_ERR_BAD_ARGS;
            int k = args[1].v.i32;
            if (k <= 0 || k > HD_RECTS_MAX) return K_OK;
            len = (uint32_t)k * 20u;
        } else if (en->fn == d_pixels) {
            if (n != 6) return K_ERR_BAD_ARGS;
            int w = args[1].v.i32, h = args[2].v.i32;
            if (w <= 0 || h <= 0 || w > 1024 || h > 4096) return K_OK;
            len = (uint32_t)w * (uint32_t)h * 4u;
        } else {
            if (n != 3) return K_ERR_BAD_ARGS;
            len = 255;
        }
        if (!s->cfg.mem_read) return K_OK;
        uint8_t* tmp = malloc(len);
        size_t got = 0;
        if (tmp && s->cfg.mem_read(s->cfg.mem_user, (uint32_t)args[arg].v.i32,
                                   tmp, len, &got) == 0 && got > 0)
            rec_add(r, en->fn, args, n, arg, tmp, (uint32_t)got);
        free(tmp);
        return K_OK;
    }
    rec_add(r, en->fn, args, n, -1, NULL, 0);
    return K_OK;
}

static int d_width(void* user, const wasm_val* args, int n_args, wasm_val* result);
static int d_height(void* user, const wasm_val* args, int n_args, wasm_val* result);
static int d_font_define(void* user, const wasm_val* args, int n_args, wasm_val* result);

/* Every drawing function is registered through this. */
static int d_entry(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    hd_entry* en = (hd_entry*)user;
    const char* posted = kernel_posted_module();
    if (!posted || en->fn == d_width || en->fn == d_height || en->fn == d_font_define)
        return en->fn(en->s, args, n_args, result);
    return record(en, posted, args, n_args);
}

void host_draw_post_event(const char* module, int finished) {
    int i = rec_slot(module, 0);
    if (i < 0) return;
    if (!finished) { g_rec[i].building.n_ops = 0; g_rec[i].building.blob_len = 0; return; }
    if (g_rec[i].building.n_ops == 0) return;     /* drew nothing: keep the last */
    recording t = g_rec[i].done;
    g_rec[i].done = g_rec[i].building;
    g_rec[i].building = t;
    g_rec[i].building.n_ops = 0;
    g_rec[i].building.blob_len = 0;
}

static int rec_read(void* user, uint32_t addr, uint8_t* buf, size_t max, size_t* out) {
    recording* r = (recording*)user;
    if (addr >= r->blob_len) { if (out) *out = 0; return -1; }
    size_t n = r->blob_len - addr;
    if (n > max) n = max;
    memcpy(buf, r->blob + addr, n);
    if (out) *out = n;
    return 0;
}

void host_draw_replay(const char* draw_module, const char* module) {
    hd_state* s = find_state(draw_module);
    int i = rec_slot(module, 0);
    if (!s || i < 0) return;
    recording* r = &g_rec[i].done;
    host_draw_mem_read keep_read = s->cfg.mem_read;
    void* keep_user = s->cfg.mem_user;
    for (int k = 0; k < r->n_ops; k++) {
        rec_op* op = &r->ops[k];
        wasm_val a[6];
        for (int j = 0; j < op->n; j++) { a[j].t = WT_I32; a[j].v.i32 = op->a[j]; }
        if (op->blob_arg >= 0) {
            a[op->blob_arg].v.i32 = (int32_t)op->blob_off;
            s->cfg.mem_read = rec_read;
            s->cfg.mem_user = r;
        }
        op->fn(s, a, op->n, NULL);
        s->cfg.mem_read = keep_read;
        s->cfg.mem_user = keep_user;
    }
}

/* ─── Backend availability ────────────────────────────────────────────── */

int host_draw_backend_available(host_draw_backend b) {
    switch (b) {
        case HOST_DRAW_BACKEND_FRAMEBUFFER: return 1;
        case HOST_DRAW_BACKEND_NULL:        return 1;
#ifdef HOST_DRAW_USE_SDL
        case HOST_DRAW_BACKEND_SDL:         return 1;
#else
        case HOST_DRAW_BACKEND_SDL:         return 0;
#endif
        default: return 0;
    }
}
const char* host_draw_backend_name(host_draw_backend b) {
    switch (b) {
        case HOST_DRAW_BACKEND_FRAMEBUFFER: return "framebuffer";
        case HOST_DRAW_BACKEND_NULL:        return "null";
        case HOST_DRAW_BACKEND_SDL:         return "sdl";
        default: return "unknown";
    }
}

/* ─── Pixel helpers (framebuffer backend) ─────────────────────────────── */

/* Is a screen point inside a convex polygon? */
static inline int poly_has(const int* px, const int* py, int n, int x, int y) {
    int sign = 0;
    for (int i = 0; i < n; i++) {
        int j = i + 1 == n ? 0 : i + 1;
        long c = (long)(px[j] - px[i]) * (y - py[i]) - (long)(py[j] - py[i]) * (x - px[i]);
        if (c == 0) continue;
        int sg = c > 0 ? 1 : -1;
        if (sign == 0) sign = sg;
        else if (sg != sign) return 0;
    }
    return 1;
}

static inline void mark_dirty(hd_state* s, int x0, int y0, int x1, int y1) {
    if (x1 <= x0 || y1 <= y0) return;
    if (s->dirty_x1 <= s->dirty_x0) {
        s->dirty_x0 = x0; s->dirty_y0 = y0; s->dirty_x1 = x1; s->dirty_y1 = y1;
        return;
    }
    if (x0 < s->dirty_x0) s->dirty_x0 = x0;
    if (y0 < s->dirty_y0) s->dirty_y0 = y0;
    if (x1 > s->dirty_x1) s->dirty_x1 = x1;
    if (y1 > s->dirty_y1) s->dirty_y1 = y1;
}

/* A canvas pixel as one 32-bit word (see host_draw_blend.h): the bytes
 * r g b a in memory are r | g << 8 | b << 16 | a << 24 on this
 * little-endian machine. */
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "host_draw.c writes canvas pixels as little-endian words"
#endif
typedef uint32_t hd_px __attribute__((may_alias, aligned(1)));

/* What a fill writes: the colour as a pixel word when opaque, else what
 * hd_blend needs. */
typedef struct {
    int      opaque;
    uint32_t c;                  /* opaque: the pixel word */
    uint32_t rb, g, ia;          /* translucent: (r | b << 16) * a, g * a, 255 - a */
} hd_ink;

static inline hd_ink make_ink(uint8_t r, uint8_t g, uint8_t b, int a) {
    hd_ink k;
    k.opaque = a == 255;
    k.c = (uint32_t)r | (uint32_t)g << 8 | (uint32_t)b << 16 | 0xff000000u;
    k.rb = ((uint32_t)r | (uint32_t)b << 16) * (uint32_t)a;
    k.g = (uint32_t)g * (uint32_t)a;
    k.ia = (uint32_t)(255 - a);
    return k;
}

/* n pixels from p on, in the ink: four at a time, then the rest */
static inline void ink_span(hd_px* p, int n, const hd_ink* k) {
    int i = 0;
    if (k->opaque) {
        uint32_t c = k->c;
        hd_v4 cv = { c, c, c, c };
        for (; i + 4 <= n; i += 4) *(hd_v4*)(p + i) = cv;
        for (; i < n; i++) p[i] = c;
    } else {
        uint32_t rb = k->rb, g = k->g, ia = k->ia;
        for (; i + 4 <= n; i += 4) {
            hd_v4* q = (hd_v4*)(p + i);
            *q = hd_blend4(*q, rb, g, ia);
        }
        for (; i < n; i++) p[i] = hd_blend(p[i], rb, g, ia);
    }
}

static inline void put_pixel(hd_state* s, int x, int y) {
    if (s->cfg.backend != HOST_DRAW_BACKEND_FRAMEBUFFER) return;
    x += s->org_x; y += s->org_y;
    if (x < s->clip_x0 || y < s->clip_y0 || x >= s->clip_x1 || y >= s->clip_y1) return;
    if (s->poly_n && !poly_has(s->poly_x, s->poly_y, s->poly_n, x, y)) return;
    if (!s->cfg.pixels) return;
    mark_dirty(s, x, y, x + 1, y + 1);
    hd_px* p = (hd_px*)s->cfg.pixels + ((size_t)y * s->cfg.width + x);
    if (s->fill_a == 255) {
        *p = (uint32_t)s->fill_r | (uint32_t)s->fill_g << 8 | (uint32_t)s->fill_b << 16 | 0xff000000u;
    } else {
        /* Source-over blend, exact integer math. */
        uint32_t a = s->fill_a;
        *p = hd_blend(*p, ((uint32_t)s->fill_r | (uint32_t)s->fill_b << 16) * a,
                      (uint32_t)s->fill_g * a, 255 - a);
    }
}

/* floor(a / b) and ceil(a / b), b != 0 */
static inline int64_t div_floor(int64_t a, int64_t b) {
    int64_t q = a / b;
    if (a % b != 0 && ((a < 0) != (b < 0))) q--;
    return q;
}
static inline int64_t div_ceil(int64_t a, int64_t b) { return -div_floor(-a, b); }

/* The part of screen row y inside the polygon clip, as poly_has decides
 * it: a point is inside when no edge's cross product is negative, or
 * none is positive. Each of the two is an interval of x on the row;
 * they are returned as [lo[0], hi[0]] and [lo[1], hi[1]] (empty when
 * hi < lo). */
static void poly_row(const hd_state* s, int y, int64_t lo[2], int64_t hi[2]) {
    const int64_t INF = (int64_t)1 << 40;
    lo[0] = lo[1] = -INF;
    hi[0] = hi[1] = INF;
    int n = s->poly_n;
    for (int i = 0; i < n; i++) {
        int j = i + 1 == n ? 0 : i + 1;
        /* cross product at (x, y): A - B * x */
        int64_t dx = s->poly_x[j] - s->poly_x[i], B = s->poly_y[j] - s->poly_y[i];
        int64_t A = dx * (y - s->poly_y[i]) + B * s->poly_x[i];
        if (B == 0) {
            if (A < 0) hi[0] = -INF - 1;          /* never >= 0 */
            if (A > 0) hi[1] = -INF - 1;          /* never <= 0 */
        } else if (B > 0) {
            int64_t f = div_floor(A, B), c = div_ceil(A, B);
            if (f < hi[0]) hi[0] = f;             /* >= 0: x <= A/B */
            if (c > lo[1]) lo[1] = c;             /* <= 0: x >= A/B */
        } else {
            int64_t f = div_floor(A, B), c = div_ceil(A, B);
            if (c > lo[0]) lo[0] = c;             /* >= 0: x >= A/B */
            if (f < hi[1]) hi[1] = f;             /* <= 0: x <= A/B */
        }
    }
}

/* Is every point of [x0,x1) x [y0,y1) inside the polygon clip? Each of
 * poly_has's two sets is convex, so it is when the four corners are in
 * the same one. */
static int poly_has_rect(const hd_state* s, int x0, int y0, int x1, int y1) {
    int xs[2] = { x0, x1 - 1 }, ys[2] = { y0, y1 - 1 };
    int both = 3;                                 /* bit 0: none negative; 1: none positive */
    for (int k = 0; k < 4 && both; k++) {
        int x = xs[k & 1], y = ys[k >> 1];
        int m = 3;
        for (int i = 0; i < s->poly_n; i++) {
            int j = i + 1 == s->poly_n ? 0 : i + 1;
            long c = (long)(s->poly_x[j] - s->poly_x[i]) * (y - s->poly_y[i]) -
                     (long)(s->poly_y[j] - s->poly_y[i]) * (x - s->poly_x[i]);
            if (c < 0) m &= ~1;
            if (c > 0) m &= ~2;
        }
        both &= m;
    }
    return both != 0;
}

/* Fill the screen rectangle [x0,x1) x [y0,y1), already clipped, with
 * the ink, inside the polygon clip if there is one. */
static void fill_area(hd_state* s, int x0, int y0, int x1, int y1, const hd_ink* k) {
    int W = s->cfg.width, n = x1 - x0;
    hd_px* row = (hd_px*)s->cfg.pixels + ((size_t)y0 * W + x0);
    if (!s->poly_n || poly_has_rect(s, x0, y0, x1, y1)) {
        if (k->opaque && n == 1) {
            for (int y = y0; y < y1; y++, row += W) *row = k->c;
        } else {
            for (int y = y0; y < y1; y++, row += W) ink_span(row, n, k);
        }
        return;
    }
    for (int y = y0; y < y1; y++, row += W) {
        int64_t lo[2], hi[2];
        poly_row(s, y, lo, hi);
        for (int t = 0; t < 2; t++) {             /* clip both to [x0, x1 - 1] */
            if (lo[t] < x0) lo[t] = x0;
            if (hi[t] > x1 - 1) hi[t] = x1 - 1;
        }
        int e0 = hi[0] < lo[0], e1 = hi[1] < lo[1];
        if (!e0 && !e1 && lo[1] <= hi[0] + 1 && lo[0] <= hi[1] + 1) {
            /* they overlap or touch: one span (each pixel once) */
            if (lo[1] < lo[0]) lo[0] = lo[1];
            if (hi[1] > hi[0]) hi[0] = hi[1];
            e1 = 1;
        }
        if (!e0) ink_span(row + (lo[0] - x0), (int)(hi[0] - lo[0] + 1), k);
        if (!e1) ink_span(row + (lo[1] - x0), (int)(hi[1] - lo[1] + 1), k);
    }
}

static void fill_rect(hd_state* s, int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    if (s->cfg.backend != HOST_DRAW_BACKEND_FRAMEBUFFER || !s->cfg.pixels) return;
    /* Clip in screen space, then write rows directly. */
    int x0 = x + s->org_x, y0 = y + s->org_y;
    int x1 = x0 + w, y1 = y0 + h;
    if (x0 < s->clip_x0) x0 = s->clip_x0;
    if (y0 < s->clip_y0) y0 = s->clip_y0;
    if (x1 > s->clip_x1) x1 = s->clip_x1;
    if (y1 > s->clip_y1) y1 = s->clip_y1;
    if (x0 >= x1 || y0 >= y1) return;
    mark_dirty(s, x0, y0, x1, y1);
    hd_ink k = make_ink(s->fill_r, s->fill_g, s->fill_b, s->fill_a);
    fill_area(s, x0, y0, x1, y1, &k);
}

/* ─── Bounded work ─────────────────────────────────────────────────────
 * A module gives any numbers: a stroke 100000 wide, a line across
 * +-2^31, a circle of radius 2^30. The loops below would run for minutes
 * on core 0, where all drawing runs. So: the stroke is at most
 * HD_STROKE_MAX wide, and every loop walks only what can be visible (the
 * clip rectangle, in the drawing's own coordinates), in 64-bit maths. */
#define HD_STROKE_MAX 64
#define HD_COORD_MAX  (1 << 20)      /* radii past this are clamped or skipped */
#define HD_LINE_SLACK 4096           /* a line end further off than this is clipped */

static void vis_box(const hd_state* s, int64_t* x0, int64_t* y0, int64_t* x1, int64_t* y1) {
    *x0 = (int64_t)s->clip_x0 - s->org_x;  *x1 = (int64_t)s->clip_x1 - 1 - s->org_x;
    *y0 = (int64_t)s->clip_y0 - s->org_y;  *y1 = (int64_t)s->clip_y1 - 1 - s->org_y;
}

/* Liang-Barsky: clip the segment to [bx0,bx1]x[by0,by1]; 0 if none of
 * it is inside. */
static int clip_seg(double* x0, double* y0, double* x1, double* y1,
                    double bx0, double by0, double bx1, double by1) {
    double dx = *x1 - *x0, dy = *y1 - *y0, t0 = 0.0, t1 = 1.0;
    double p[4] = { -dx, dx, -dy, dy };
    double q[4] = { *x0 - bx0, bx1 - *x0, *y0 - by0, by1 - *y0 };
    for (int i = 0; i < 4; i++) {
        if (p[i] == 0.0) { if (q[i] < 0.0) return 0; continue; }
        double t = q[i] / p[i];
        if (p[i] < 0.0) { if (t > t1) return 0; if (t > t0) t0 = t; }
        else            { if (t < t0) return 0; if (t < t1) t1 = t; }
    }
    double nx0 = *x0 + t0 * dx, ny0 = *y0 + t0 * dy;
    double nx1 = *x0 + t1 * dx, ny1 = *y0 + t1 * dy;
    *x0 = nx0; *y0 = ny0; *x1 = nx1; *y1 = ny1;
    return 1;
}

static void stroke_line(hd_state* s, int x0, int y0, int x1, int y1) {
    /* Bresenham, a sw x sw block per point. A line with an end far off
     * the screen (more than HD_LINE_SLACK past what can be seen) is first
     * clipped to the box grown by that slack, so the walk stays short;
     * an ordinary line is drawn exactly as before (clipping moves a
     * partly hidden line's pixels by one). */
    {
        int64_t vx0, vy0, vx1, vy1;
        vis_box(s, &vx0, &vy0, &vx1, &vy1);
        int64_t bx0 = vx0 - HD_LINE_SLACK, by0 = vy0 - HD_LINE_SLACK;
        int64_t bx1 = vx1 + HD_LINE_SLACK, by1 = vy1 + HD_LINE_SLACK;
        if (x0 < bx0 || x0 > bx1 || y0 < by0 || y0 > by1 ||
            x1 < bx0 || x1 > bx1 || y1 < by0 || y1 > by1) {
            double a = x0, b = y0, c = x1, d = y1;
            if (!clip_seg(&a, &b, &c, &d, (double)bx0, (double)by0,
                          (double)bx1, (double)by1)) return;
            x0 = (int)lround(a); y0 = (int)lround(b); x1 = (int)lround(c); y1 = (int)lround(d);
        }
    }
    int dx = abs(x1 - x0), dy = -abs(y1 - y0);
    int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    /* Stroke color via temporary swap */
    uint8_t fr = s->fill_r, fg = s->fill_g, fb = s->fill_b;
    s->fill_r = s->stroke_r; s->fill_g = s->stroke_g; s->fill_b = s->stroke_b;
    int sw = s->stroke_w < 1 ? 1 : s->stroke_w;
    while (1) {
        /* Draw a sw×sw block centered on (x0,y0) for thick lines */
        int half = sw / 2;
        for (int oy = -half; oy <= half; oy++)
            for (int ox = -half; ox <= half; ox++)
                put_pixel(s, x0 + ox, y0 + oy);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
    s->fill_r = fr; s->fill_g = fg; s->fill_b = fb;
}

static void stroke_rect(hd_state* s, int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    stroke_line(s, x,         y,         x + w - 1, y);
    stroke_line(s, x,         y + h - 1, x + w - 1, y + h - 1);
    stroke_line(s, x,         y,         x,         y + h - 1);
    stroke_line(s, x + w - 1, y,         x + w - 1, y + h - 1);
}

static void fill_circle(hd_state* s, int cx, int cy, int r) {
    if (r <= 0) return;
    if (r > HD_COORD_MAX) r = HD_COORD_MAX;
    int64_t vx0, vy0, vx1, vy1;
    vis_box(s, &vx0, &vy0, &vx1, &vy1);
    int64_t r2 = (int64_t)r * r;
    /* only the rows that can be seen */
    int64_t dya = -(int64_t)r, dyb = r;
    if (dya < vy0 - cy) dya = vy0 - cy;
    if (dyb > vy1 - cy) dyb = vy1 - cy;
    for (int64_t dy = dya; dy <= dyb; dy++) {
        int64_t dy2 = dy * dy;
        int64_t m = (int64_t)sqrt((double)(r2 - dy2));
        while (m < r && (m + 1) * (m + 1) + dy2 <= r2) m++;
        while (m > 0 && m * m + dy2 > r2) m--;
        int64_t xa = (int64_t)cx - m, xb = (int64_t)cx + m;
        if (xa < vx0) xa = vx0;
        if (xb > vx1) xb = vx1;
        if (xa > xb) continue;
        if (!s->poly_n) {
            fill_rect(s, (int)xa, (int)(cy + dy), (int)(xb - xa + 1), 1);
        } else {
            for (int64_t x = xa; x <= xb; x++) put_pixel(s, (int)x, (int)(cy + dy));
        }
    }
}

static void stroke_circle(hd_state* s, int cx, int cy, int r) {
    /* Midpoint circle + stroke color */
    if (r <= 0 || r > HD_COORD_MAX) return;
    {   /* nothing of it can be seen: done */
        int64_t vx0, vy0, vx1, vy1;
        vis_box(s, &vx0, &vy0, &vx1, &vy1);
        if ((int64_t)cx + r < vx0 || (int64_t)cx - r > vx1 ||
            (int64_t)cy + r < vy0 || (int64_t)cy - r > vy1) return;
    }
    uint8_t fr = s->fill_r, fg = s->fill_g, fb = s->fill_b;
    s->fill_r = s->stroke_r; s->fill_g = s->stroke_g; s->fill_b = s->stroke_b;
    int x = r, y = 0, err = 1 - r;
    while (x >= y) {
        put_pixel(s, cx + x, cy + y); put_pixel(s, cx - x, cy + y);
        put_pixel(s, cx + x, cy - y); put_pixel(s, cx - x, cy - y);
        put_pixel(s, cx + y, cy + x); put_pixel(s, cx - y, cy + x);
        put_pixel(s, cx + y, cy - x); put_pixel(s, cx - y, cy - x);
        y++;
        if (err < 0) err += 2*y + 1;
        else { x--; err += 2*(y - x) + 1; }
    }
    s->fill_r = fr; s->fill_g = fg; s->fill_b = fb;
}

static void fill_tri(hd_state* s, int x1, int y1,
                                   int x2, int y2,
                                   int x3, int y3) {
    /* Bounding-box scan + edge function test. Simple, correct. */
    int xmin = x1; if (x2 < xmin) xmin = x2; if (x3 < xmin) xmin = x3;
    int ymin = y1; if (y2 < ymin) ymin = y2; if (y3 < ymin) ymin = y3;
    int xmax = x1; if (x2 > xmax) xmax = x2; if (x3 > xmax) xmax = x3;
    int ymax = y1; if (y2 > ymax) ymax = y2; if (y3 > ymax) ymax = y3;
    if (xmin < 0) xmin = 0;
    if (ymin < 0) ymin = 0;
    if (xmax >= s->cfg.width)  xmax = s->cfg.width  - 1;
    if (ymax >= s->cfg.height) ymax = s->cfg.height - 1;
    /* Edge function */
    #define EDGE(ax, ay, bx, by, px, py) \
        (((bx) - (ax)) * ((py) - (ay)) - ((by) - (ay)) * ((px) - (ax)))
    for (int y = ymin; y <= ymax; y++) {
        for (int x = xmin; x <= xmax; x++) {
            int w0 = EDGE(x2, y2, x3, y3, x, y);
            int w1 = EDGE(x3, y3, x1, y1, x, y);
            int w2 = EDGE(x1, y1, x2, y2, x, y);
            /* Allow either winding */
            if ((w0 >= 0 && w1 >= 0 && w2 >= 0) ||
                (w0 <= 0 && w1 <= 0 && w2 <= 0))
                put_pixel(s, x, y);
        }
    }
    #undef EDGE
}

/* Rounded rect: filled rect minus four corner squares + four arc fills. */
static void fill_rrect(hd_state* s, int x, int y, int w, int h, int r) {
    if (w <= 0 || h <= 0) return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    if (r <= 0) { fill_rect(s, x, y, w, h); return; }
    /* Center horizontal band (full width) */
    fill_rect(s, x, y + r, w, h - 2 * r);
    /* Top and bottom bands (excluding corners) */
    fill_rect(s, x + r, y,         w - 2 * r, r);
    fill_rect(s, x + r, y + h - r, w - 2 * r, r);
    /* Four corner quadrants via circle scan, over the rows and columns
     * of them that can be seen only. */
    int64_t r2 = (int64_t)r * r;
    int64_t vx0, vy0, vx1, vy1;
    vis_box(s, &vx0, &vy0, &vx1, &vy1);
    /* dy shows in the top corners when y+r-1-dy is visible, in the bottom
     * ones when y+h-r+dy is; dx likewise for left and right */
    int64_t ta = (int64_t)y + r - 1 - vy1, tb = (int64_t)y + r - 1 - vy0;
    int64_t ba = vy0 - ((int64_t)y + h - r), bb = vy1 - ((int64_t)y + h - r);
    int64_t la = (int64_t)x + r - 1 - vx1, lb = (int64_t)x + r - 1 - vx0;
    int64_t ra = vx0 - ((int64_t)x + w - r), rb = vx1 - ((int64_t)x + w - r);
    int64_t dy_lo = ta < ba ? ta : ba, dy_hi = tb > bb ? tb : bb;
    int64_t dx_lo = la < ra ? la : ra, dx_hi = lb > rb ? lb : rb;
    if (dy_lo < 0) dy_lo = 0;
    if (dy_hi > r) dy_hi = r;
    if (dx_lo < 0) dx_lo = 0;
    if (dx_hi > r) dx_hi = r;
    for (int64_t dy = dy_lo; dy <= dy_hi; dy++) {
        if (!((dy >= ta && dy <= tb) || (dy >= ba && dy <= bb))) continue;
        int64_t dy2 = dy * dy;
        for (int64_t dx = dx_lo; dx <= dx_hi; dx++) {
            if (!((dx >= la && dx <= lb) || (dx >= ra && dx <= rb))) continue;
            if (dx*dx + dy2 <= r2) {
                put_pixel(s, x + r - 1 - dx,         y + r - 1 - dy);
                put_pixel(s, x + w - r     + dx,     y + r - 1 - dy);
                put_pixel(s, x + r - 1 - dx,         y + h - r + dy);
                put_pixel(s, x + w - r     + dx,     y + h - r + dy);
            }
        }
    }
}

/* HSL → RGB (matches the live host's formula). h in [0,360), s/l in [0,100]. */
static void hsl_to_rgb(int h, int s_pct, int l_pct,
                       uint8_t* r, uint8_t* g, uint8_t* b) {
    while (h < 0) h += 360;
    h %= 360;
    double S = s_pct / 100.0, L = l_pct / 100.0;
    double a = S * (L < 1.0 - L ? L : 1.0 - L);
    double rf, gf, bf;
    #define F(n) ({ \
        double k = fmod((n) + h / 30.0, 12.0); \
        double t = k - 3.0; \
        if (t > 9.0 - k) t = 9.0 - k; \
        if (t > 1.0)     t = 1.0; \
        if (t < -1.0)    t = -1.0; \
        L - a * t; \
    })
    rf = F(0); gf = F(8); bf = F(4);
    #undef F
    int ri = (int)(rf * 255 + 0.5);
    int gi = (int)(gf * 255 + 0.5);
    int bi = (int)(bf * 255 + 0.5);
    if (ri < 0) ri = 0;
    if (ri > 255) ri = 255;
    if (gi < 0) gi = 0;
    if (gi > 255) gi = 255;
    if (bi < 0) bi = 0;
    if (bi > 255) bi = 255;
    *r = (uint8_t)ri; *g = (uint8_t)gi; *b = (uint8_t)bi;
}

/* 8x16 DejaVu Sans Mono Bold font. Generated by tools/gen_font.py at build
 * time from /usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf at size 13.
 * 95 glyphs (0x20..0x7E) × 16 rows × 1 byte = 1520 bytes.
 * Bit 7 (0x80) = leftmost pixel; rows are top-to-bottom. */

static void draw_glyph(hd_state* s, int x, int y, int sz, char c) {
    (void)sz;  /* legacy parameter, ignored */
    if (c < FONT_FIRST || c > FONT_LAST) return;
    const uint8_t* g = (s->face > 0 && s->face < HD_FACES && g_face_ok[s->face])
                       ? g_faces[s->face][(int)c - FONT_FIRST]
                       : font_8x16[(int)c - FONT_FIRST];
    int k = s->text_scale < 1 ? 1 : s->text_scale;
    for (int row = 0; row < FONT_CELL_H; row++) {
        uint8_t bits = g[row];
        if (!bits) continue;  /* fast path for empty rows */
        if (k == 1 && s->poly_n) {
            /* a pixel outside the polygon is not dirty: one at a time */
            for (int col = 0; col < FONT_CELL_W; col++)
                if (bits & (0x80 >> col)) put_pixel(s, x + col, y + row);
            continue;
        }
        /* each run of set bits as one rect: the same pixels, once each */
        for (int col = 0; col < FONT_CELL_W; ) {
            if (!(bits & (0x80 >> col))) { col++; continue; }
            int run = 1;
            while (col + run < FONT_CELL_W && (bits & (0x80 >> (col + run)))) run++;
            fill_rect(s, x + col * k, y + row * k, run * k, k);
            col += run;
        }
    }
}

static void draw_textnum(hd_state* s, int x, int y, int sz, int value) {
    (void)sz;
    char buf[16];
    snprintf(buf, sizeof(buf), "%d", value);
    int cw = FONT_CELL_W * (s->text_scale < 1 ? 1 : s->text_scale);
    for (int i = 0; buf[i]; i++) {
        draw_glyph(s, x + i * cw, y, sz, buf[i]);
    }
}

static void draw_str_from_mem(hd_state* s, int x, int y, uint32_t addr) {
    if (!s->cfg.mem_read) {
        put_pixel(s, x, y);
        return;
    }
    uint8_t buf[256];
    size_t got = 0;
    if (s->cfg.mem_read(s->cfg.mem_user, addr, buf,
                        sizeof(buf) - 1, &got) != 0) return;
    if (got >= sizeof(buf)) got = sizeof(buf) - 1;
    buf[got] = 0;
    int cw = FONT_CELL_W * (s->text_scale < 1 ? 1 : s->text_scale);
    for (size_t i = 0; i < got; i++) {
        if (buf[i] == 0) break;       /* C-style null-terminated string */
        draw_glyph(s, x + (int)i * cw, y, s->font_sz, (char)buf[i]);
    }
}

/* ─── Native-function adapters (kernel ABI: wasm_val args/result) ─────── */

#define A(i) args[i].v.i32
#define NEED(n) do { if (n_args != (n)) return K_ERR_BAD_ARGS; } while(0)

static int d_clear(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    if (s->cfg.backend == HOST_DRAW_BACKEND_NULL) return K_OK;
    NEED(3);
    uint8_t r = (uint8_t)A(0), g = (uint8_t)A(1), b = (uint8_t)A(2);
    if (s->cfg.backend == HOST_DRAW_BACKEND_FRAMEBUFFER && s->cfg.pixels) {
        /* the clip area: a program's window, or all of the screen */
        mark_dirty(s, s->clip_x0, s->clip_y0, s->clip_x1, s->clip_y1);
        /* the clip stays inside the canvas; ignores the origin and the
         * polygon clip */
        int x0 = s->clip_x0 < 0 ? 0 : s->clip_x0, y0 = s->clip_y0 < 0 ? 0 : s->clip_y0;
        int x1 = s->clip_x1 > s->cfg.width ? s->cfg.width : s->clip_x1;
        int y1 = s->clip_y1 > s->cfg.height ? s->cfg.height : s->clip_y1;
        hd_ink k = make_ink(r, g, b, 255);
        for (int y = y0; y < y1; y++)
            ink_span((hd_px*)s->cfg.pixels + ((size_t)y * s->cfg.width + x0), x1 - x0, &k);
    }
    return K_OK;
}

static int d_fill(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    NEED(3);
    s->fill_r = (uint8_t)A(0); s->fill_g = (uint8_t)A(1); s->fill_b = (uint8_t)A(2);
    return K_OK;
}

static int d_alpha(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    NEED(1);
    int a = A(0);
    if (a < 0) a = 0;
    if (a > 255) a = 255;
    s->fill_a = (uint8_t)a;
    return K_OK;
}

static int d_hsl(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    NEED(3);
    hsl_to_rgb(A(0), A(1), A(2), &s->fill_r, &s->fill_g, &s->fill_b);
    return K_OK;
}

static int d_stroke_color(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    NEED(3);
    s->stroke_r = (uint8_t)A(0); s->stroke_g = (uint8_t)A(1); s->stroke_b = (uint8_t)A(2);
    return K_OK;
}

static int d_stroke(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    NEED(1);
    int w = A(0); if (w < 1) w = 1;
    if (w > HD_STROKE_MAX) w = HD_STROKE_MAX;
    s->stroke_w = w;
    return K_OK;
}

static int d_rect(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    if (s->cfg.backend == HOST_DRAW_BACKEND_NULL) return K_OK;
    NEED(4);
    fill_rect(s, A(0), A(1), A(2), A(3));
    return K_OK;
}

static int d_rect_stroke(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    if (s->cfg.backend == HOST_DRAW_BACKEND_NULL) return K_OK;
    NEED(4);
    stroke_rect(s, A(0), A(1), A(2), A(3));
    return K_OK;
}

static int d_rrect(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    if (s->cfg.backend == HOST_DRAW_BACKEND_NULL) return K_OK;
    NEED(5);
    fill_rrect(s, A(0), A(1), A(2), A(3), A(4));
    return K_OK;
}

static int d_circle(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    if (s->cfg.backend == HOST_DRAW_BACKEND_NULL) return K_OK;
    NEED(3);
    fill_circle(s, A(0), A(1), A(2));
    return K_OK;
}

static int d_circle_stroke(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    if (s->cfg.backend == HOST_DRAW_BACKEND_NULL) return K_OK;
    NEED(3);
    stroke_circle(s, A(0), A(1), A(2));
    return K_OK;
}

static int d_line(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    if (s->cfg.backend == HOST_DRAW_BACKEND_NULL) return K_OK;
    NEED(4);
    stroke_line(s, A(0), A(1), A(2), A(3));
    return K_OK;
}

static int d_tri(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    if (s->cfg.backend == HOST_DRAW_BACKEND_NULL) return K_OK;
    NEED(6);
    fill_tri(s, A(0), A(1), A(2), A(3), A(4), A(5));
    return K_OK;
}

static int d_pixel(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    if (s->cfg.backend == HOST_DRAW_BACKEND_NULL) return K_OK;
    NEED(2);
    put_pixel(s, A(0), A(1));
    return K_OK;
}

static int d_text(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    if (s->cfg.backend == HOST_DRAW_BACKEND_NULL) return K_OK;
    NEED(4);
    draw_textnum(s, A(0), A(1), A(2), A(3));
    return K_OK;
}

static int d_textnum(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    if (s->cfg.backend == HOST_DRAW_BACKEND_NULL) return K_OK;
    NEED(3);
    draw_textnum(s, A(0), A(1), s->font_sz, A(2));
    return K_OK;
}

static int d_str(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    if (s->cfg.backend == HOST_DRAW_BACKEND_NULL) return K_OK;
    NEED(3);
    draw_str_from_mem(s, A(0), A(1), (uint32_t)A(2));
    return K_OK;
}

static int d_font(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    NEED(1);
    int sz = A(0);
    if (sz < 4) sz = 4;
    if (sz > 256) sz = 256;
    s->font_sz = sz;
    return K_OK;
}

static int d_camera(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result; (void)user;
    NEED(2);
    /* No-op for framebuffer backend (matches live host's no-op stub) */
    (void)A(0); (void)A(1);
    return K_OK;
}

/* host_draw_clip(x, y, w, h): limit drawing to a screen rectangle.
 * w <= 0 or h <= 0 resets to the whole canvas. */
static void reset_clip(hd_state* s) {
    s->clip_x0 = s->lim_x0; s->clip_y0 = s->lim_y0;
    s->clip_x1 = s->lim_x1; s->clip_y1 = s->lim_y1;
}
static int d_clip(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    NEED(4);
    if (A(2) <= 0 || A(3) <= 0) { reset_clip(s); return K_OK; }
    int x0 = A(0), y0 = A(1), x1 = A(0) + A(2), y1 = A(1) + A(3);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x0 < s->lim_x0) x0 = s->lim_x0;
    if (y0 < s->lim_y0) y0 = s->lim_y0;
    if (x1 > s->lim_x1) x1 = s->lim_x1;
    if (y1 > s->lim_y1) y1 = s->lim_y1;
    if (x1 < x0) x1 = x0;
    if (y1 < y0) y1 = y0;
    s->clip_x0 = x0; s->clip_y0 = y0; s->clip_x1 = x1; s->clip_y1 = y1;
    return K_OK;
}

/* host_draw_limit(x, y, w, h): every clip from now on stays inside this
 * screen rectangle, and the clip becomes it; w <= 0 or h <= 0 lifts the
 * limit (the whole canvas). */
static int d_limit(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    NEED(4);
    s->lim_x0 = 0; s->lim_y0 = 0; s->lim_x1 = s->cfg.width; s->lim_y1 = s->cfg.height;
    if (A(2) > 0 && A(3) > 0) {
        int x0 = A(0), y0 = A(1), x1 = A(0) + A(2), y1 = A(1) + A(3);
        if (x0 > s->lim_x0) s->lim_x0 = x0;
        if (y0 > s->lim_y0) s->lim_y0 = y0;
        if (x1 < s->lim_x1) s->lim_x1 = x1;
        if (y1 < s->lim_y1) s->lim_y1 = y1;
        if (s->lim_x1 < s->lim_x0) s->lim_x1 = s->lim_x0;
        if (s->lim_y1 < s->lim_y0) s->lim_y1 = s->lim_y0;
    }
    reset_clip(s);
    return K_OK;
}
/* A regular polygon with `sides` corners inscribed in the ellipse centred
 * on (cx, cy) with radii (rx, ry), in screen coordinates. Odd counts
 * point up; even counts have a flat top. Returns the corner count. */
static int make_poly(hd_state* s, int cx, int cy, int rx, int ry, int sides,
                     int* px, int* py) {
    if (sides < 3) return 0;
    if (sides > HD_POLY_MAX) sides = HD_POLY_MAX;
    if (rx > HD_COORD_MAX) rx = HD_COORD_MAX;
    if (rx < -HD_COORD_MAX) rx = -HD_COORD_MAX;
    if (ry > HD_COORD_MAX) ry = HD_COORD_MAX;
    if (ry < -HD_COORD_MAX) ry = -HD_COORD_MAX;
    double step = 6.283185307179586 / sides;
    double a0 = -1.5707963267948966 + ((sides & 1) ? 0.0 : step / 2.0);
    for (int i = 0; i < sides; i++) {
        double a = a0 + step * i;
        px[i] = cx + s->org_x + (int)lround(cos(a) * rx);
        py[i] = cy + s->org_y + (int)lround(sin(a) * ry);
    }
    return sides;
}

/* host_draw_poly(cx, cy, rx, ry, sides): fill that polygon. */
static int d_poly(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    NEED(5);
    if (s->cfg.backend != HOST_DRAW_BACKEND_FRAMEBUFFER || !s->cfg.pixels) return K_OK;
    int px[HD_POLY_MAX], py[HD_POLY_MAX];
    int n = make_poly(s, A(0), A(1), A(2), A(3), A(4), px, py);
    if (!n) return K_OK;
    int x0 = px[0], x1 = px[0], y0 = py[0], y1 = py[0];
    for (int i = 1; i < n; i++) {
        if (px[i] < x0) x0 = px[i];
        if (px[i] > x1) x1 = px[i];
        if (py[i] < y0) y0 = py[i];
        if (py[i] > y1) y1 = py[i];
    }
    int ox = s->org_x, oy = s->org_y;
    /* the corners are in screen coordinates: walk only the clip box */
    if (x0 < s->clip_x0) x0 = s->clip_x0;
    if (y0 < s->clip_y0) y0 = s->clip_y0;
    if (x1 > s->clip_x1 - 1) x1 = s->clip_x1 - 1;
    if (y1 > s->clip_y1 - 1) y1 = s->clip_y1 - 1;
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++)
            if (poly_has(px, py, n, x, y)) put_pixel(s, x - ox, y - oy);
    return K_OK;
}

/* host_draw_clip_poly(cx, cy, rx, ry, sides): limit drawing to the inside
 * of that polygon as well as the clip rectangle. sides < 3 removes it. */
static int d_clip_poly(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    NEED(5);
    s->poly_n = make_poly(s, A(0), A(1), A(2), A(3), A(4), s->poly_x, s->poly_y);
    return K_OK;
}

/* host_draw_face(n): draw text in font face n (0 = built-in). A face
 * that has not been defined falls back to the built-in one.
 * host_draw_font_define(n, addr): define face n from 95 glyphs of 16
 * bytes each in the caller's memory (space to ~, high bit = left). */
static int d_face(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    NEED(1);
    ((hd_state*)user)->face = A(0);
    return K_OK;
}
static int d_font_define(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    NEED(2);
    int n = A(0);
    if (n < 1 || n >= HD_FACES || !s->cfg.mem_read) return K_OK;
    static uint8_t buf[FONT_COUNT * FONT_CELL_H];
    size_t got = 0;
    if (s->cfg.mem_read(s->cfg.mem_user, (uint32_t)A(1), buf, sizeof(buf), &got) != 0 ||
        got != sizeof(buf)) return K_OK;
    memcpy(g_faces[n], buf, sizeof(buf));
    g_face_ok[n] = 1;
    return K_OK;
}

/* host_draw_text_scale(n): draw text n times its normal 8x16 size. */
static int d_text_scale(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    NEED(1);
    s->text_scale = A(0) < 1 ? 1 : (A(0) > 8 ? 8 : A(0));
    return K_OK;
}

/* host_draw_pixels(addr, w, h, x, y, scale): draw a block of pixels held
 * in the caller's memory: w*h pixels, four bytes each (red, green, blue,
 * alpha), row by row from the top. Each is drawn `scale` screen pixels
 * wide and high, the block's top-left corner at (x, y). Origin and clip
 * apply as for every other drawing call; alpha 0 leaves the screen as it
 * is and values in between blend. */
#define HD_PIXELS_MAX_W 1024
static int d_pixels(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    NEED(6);
    int w = A(1), h = A(2), sc = A(5) < 1 ? 1 : A(5);
    if (w <= 0 || h <= 0 || w > HD_PIXELS_MAX_W || h > 4096 || sc > 64) return K_OK;
    if (s->cfg.backend != HOST_DRAW_BACKEND_FRAMEBUFFER || !s->cfg.pixels ||
        !s->cfg.mem_read) return K_OK;
    int x0 = A(3) + s->org_x, y0 = A(4) + s->org_y;
    /* the part of the block inside the clip, in screen coordinates */
    int cx0 = x0 < s->clip_x0 ? s->clip_x0 : x0;
    int cy0 = y0 < s->clip_y0 ? s->clip_y0 : y0;
    int cx1 = x0 + w * sc > s->clip_x1 ? s->clip_x1 : x0 + w * sc;
    int cy1 = y0 + h * sc > s->clip_y1 ? s->clip_y1 : y0 + h * sc;
    if (cx0 >= cx1 || cy0 >= cy1) return K_OK;
    static uint8_t row[HD_PIXELS_MAX_W * 4];
    int have = -1;                        /* which source row is in `row` */
    mark_dirty(s, cx0, cy0, cx1, cy1);
    for (int yy = cy0; yy < cy1; yy++) {
        int sy = (yy - y0) / sc;
        if (sy != have) {
            size_t got = 0;
            if (s->cfg.mem_read(s->cfg.mem_user,
                                (uint32_t)A(0) + (uint32_t)sy * (uint32_t)w * 4u,
                                row, (size_t)w * 4, &got) != 0 || got != (size_t)w * 4)
                return K_OK;
            have = sy;
        }
        hd_px* p = (hd_px*)s->cfg.pixels + ((size_t)yy * s->cfg.width + cx0);
        /* source column and how many screen pixels of it are left */
        int sx = (cx0 - x0) / sc, left = sc - (cx0 - x0) % sc;
        for (int xx = cx0; xx < cx1; xx++, p++) {
            const uint8_t* q = row + sx * 4;
            if (--left == 0) { sx++; left = sc; }
            uint32_t a = q[3];
            if (a == 0) continue;
            if (s->poly_n && !poly_has(s->poly_x, s->poly_y, s->poly_n, xx, yy)) continue;
            if (a == 255)
                *p = (uint32_t)q[0] | (uint32_t)q[1] << 8 | (uint32_t)q[2] << 16 | 0xff000000u;
            else
                *p = hd_blend(*p, ((uint32_t)q[0] | (uint32_t)q[2] << 16) * a,
                              (uint32_t)q[1] * a, 255 - a);
        }
    }
    return K_OK;
}

/* host_draw_rects(addr, n): n filled rectangles, one call. The records
 * are in the caller's memory at addr, 5 words each (little-endian i32):
 * x, y, w, h, rgb with rgb = r << 16 | g << 8 | b. Each is drawn exactly
 * as host_draw_fill(r, g, b) then host_draw_rect(x, y, w, h) would be
 * (origin, clip, polygon clip and alpha apply), so the fill colour is
 * the last record's afterwards. n is at most HD_RECTS_MAX; more, or
 * fewer than 1, draws nothing. */
static int d_rects(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    NEED(2);
    int n = A(1);
    if (n <= 0 || n > HD_RECTS_MAX || !s->cfg.mem_read) return K_OK;
    /* read in blocks of 512 records (a program's batch is usually one) */
    static int32_t buf[512 * 5];
    uint32_t addr = (uint32_t)A(0);
    int draw = s->cfg.backend == HOST_DRAW_BACKEND_FRAMEBUFFER && s->cfg.pixels;
    while (n > 0) {
        int k = n > 512 ? 512 : n;
        size_t got = 0;
        if (s->cfg.mem_read(s->cfg.mem_user, addr, (uint8_t*)buf, (size_t)k * 20, &got) != 0)
            return K_OK;
        if (got != (size_t)k * 20) {
            /* the memory ends inside: draw the whole groups of 64 records
             * before its end, as reading 64 at a time did, and stop */
            k = (int)(got / (64 * 20)) * 64;
            n = k;
        }
        for (int i = 0; i < k; i++) {
            const int32_t* v = buf + i * 5;       /* little-endian words, as in memory */
            s->fill_r = (uint8_t)(v[4] >> 16);
            s->fill_g = (uint8_t)(v[4] >> 8);
            s->fill_b = (uint8_t)v[4];
            if (draw) fill_rect(s, v[0], v[1], v[2], v[3]);
        }
        addr += (uint32_t)k * 20u;
        n -= k;
    }
    return K_OK;
}

/* host_draw_origin(x, y): offset added to every coordinate drawn. */
static int d_origin(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    hd_state* s = (hd_state*)user;
    NEED(2);
    s->org_x = A(0); s->org_y = A(1);
    return K_OK;
}
/* host_draw_present(): the frame is complete and should be shown. */
static int d_present(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)args; (void)n_args; (void)result;
    ((hd_state*)user)->present = 1;
    return K_OK;
}

/* width/height return canvas dimensions */
static int d_width(void* user, const wasm_val* args, int n_args,
                   wasm_val* result) {
    (void)args; (void)n_args;
    hd_state* s = (hd_state*)user;
    if (result) { result->t = WT_I32; result->v.i32 = s->cfg.width; }
    return K_OK;
}
static int d_height(void* user, const wasm_val* args, int n_args,
                    wasm_val* result) {
    (void)args; (void)n_args;
    hd_state* s = (hd_state*)user;
    if (result) { result->t = WT_I32; result->v.i32 = s->cfg.height; }
    return K_OK;
}

#undef A
#undef NEED

/* ─── Registration ────────────────────────────────────────────────────── */

int host_draw_register(kernel_t* k, const char* module_name,
                       const host_draw_config* cfg) {
    if (!k || !module_name || !cfg) return K_ERR_BAD_ARGS;
    if (find_state(module_name)) return K_ERR_DUPLICATE;

    hd_state* s = calloc(1, sizeof(hd_state));
    if (!s) return K_ERR_OOM;
    s->module_name = strdup(module_name);
    if (!s->module_name) { free(s); return K_ERR_OOM; }
    s->cfg = *cfg;
    /* Defaults */
    s->fill_r = s->fill_g = s->fill_b = 255;
    s->fill_a = 255;
    s->stroke_r = s->stroke_g = s->stroke_b = 0;
    s->stroke_w = 1;
    s->font_sz = 12;
    if (s->cfg.width  <= 0) s->cfg.width  = 320;
    if (s->cfg.height <= 0) s->cfg.height = 240;
    s->clip_x0 = 0; s->clip_y0 = 0;
    s->clip_x1 = s->cfg.width; s->clip_y1 = s->cfg.height;
    s->lim_x0 = 0; s->lim_y0 = 0;
    s->lim_x1 = s->cfg.width; s->lim_y1 = s->cfg.height;

    /* Allocate pixels if needed */
    if (s->cfg.backend == HOST_DRAW_BACKEND_FRAMEBUFFER && !s->cfg.pixels) {
        size_t n = (size_t)s->cfg.width * s->cfg.height * 4;
        s->cfg.pixels = calloc(1, n);
        if (!s->cfg.pixels) {
            free(s->module_name); free(s); return K_ERR_OOM;
        }
        s->owns_pixels = 1;
    }

    int rc = kernel_register_module(k, module_name, MODULE_DRIVER_INPROC, NULL);
    if (rc != K_OK) goto fail_state;

    /* Register every draw function. */
    wasm_type p1[1] = { WT_I32 };
    wasm_type p2[2] = { WT_I32, WT_I32 };
    wasm_type p3[3] = { WT_I32, WT_I32, WT_I32 };
    wasm_type p4[4] = { WT_I32, WT_I32, WT_I32, WT_I32 };
    wasm_type p5[5] = { WT_I32, WT_I32, WT_I32, WT_I32, WT_I32 };
    wasm_type p6[6] = { WT_I32, WT_I32, WT_I32, WT_I32, WT_I32, WT_I32 };

    struct {
        const char* name;
        const wasm_type* params;
        int n_params;
        wasm_type ret;
        native_fn fn;
    } regs[] = {
        { "host_draw_clear",         p3, 3, WT_VOID, d_clear         },
        { "host_draw_fill",          p3, 3, WT_VOID, d_fill          },
        { "host_draw_alpha",         p1, 1, WT_VOID, d_alpha         },
        { "host_draw_hsl",           p3, 3, WT_VOID, d_hsl           },
        { "host_draw_stroke_color",  p3, 3, WT_VOID, d_stroke_color  },
        { "host_draw_stroke",        p1, 1, WT_VOID, d_stroke        },
        { "host_draw_rect",          p4, 4, WT_VOID, d_rect          },
        { "host_draw_rect_stroke",   p4, 4, WT_VOID, d_rect_stroke   },
        { "host_draw_rrect",         p5, 5, WT_VOID, d_rrect         },
        { "host_draw_circle",        p3, 3, WT_VOID, d_circle        },
        { "host_draw_circle_stroke", p3, 3, WT_VOID, d_circle_stroke },
        { "host_draw_line",          p4, 4, WT_VOID, d_line          },
        { "host_draw_tri",           p6, 6, WT_VOID, d_tri           },
        { "host_draw_pixel",         p2, 2, WT_VOID, d_pixel         },
        { "host_draw_text",          p4, 4, WT_VOID, d_text          },
        { "host_draw_textnum",       p3, 3, WT_VOID, d_textnum       },
        { "host_draw_str",           p3, 3, WT_VOID, d_str           },
        { "host_draw_font",          p1, 1, WT_VOID, d_font          },
        { "host_draw_camera",        p2, 2, WT_VOID, d_camera        },
        { "host_draw_width",         NULL, 0, WT_I32, d_width        },
        { "host_draw_height",        NULL, 0, WT_I32, d_height       },
        { "host_draw_clip",          p4, 4, WT_VOID, d_clip          },
        { "host_draw_limit",         p4, 4, WT_VOID, d_limit         },
        { "host_draw_origin",        p2, 2, WT_VOID, d_origin        },
        { "host_draw_present",       NULL, 0, WT_VOID, d_present     },
        { "host_draw_text_scale",    p1, 1, WT_VOID, d_text_scale    },
        { "host_draw_face",          p1, 1, WT_VOID, d_face          },
        { "host_draw_font_define",   p2, 2, WT_VOID, d_font_define   },
        { "host_draw_poly",          p5, 5, WT_VOID, d_poly          },
        { "host_draw_clip_poly",     p5, 5, WT_VOID, d_clip_poly     },
        { "host_draw_pixels",        p6, 6, WT_VOID, d_pixels        },
        { "host_draw_rects",         p2, 2, WT_VOID, d_rects         },
    };
    size_t n_regs = sizeof(regs) / sizeof(regs[0]);
    s->entries = calloc(n_regs, sizeof(hd_entry));
    if (!s->entries) { rc = K_ERR_OOM; goto fail_kernel; }
    for (size_t i = 0; i < n_regs; i++) {
        s->entries[i].fn = regs[i].fn;
        s->entries[i].s = s;
        rc = kernel_register_function(k, module_name, regs[i].name,
                                      regs[i].params, regs[i].n_params,
                                      regs[i].ret, d_entry, 0, &s->entries[i]);
        if (rc != K_OK) goto fail_kernel;
    }

    rc = kernel_mark_ready(k, module_name);
    if (rc != K_OK) goto fail_kernel;

    s->next = g_states;
    g_states = s;
    return K_OK;

fail_kernel:
    kernel_unregister_module(k, module_name);
fail_state:
    free(s->entries);
    if (s->owns_pixels) free(s->cfg.pixels);
    free(s->module_name);
    free(s);
    return rc;
}

int host_draw_reconfigure(const char* module_name,
                          const host_draw_config* cfg) {
    if (!module_name || !cfg) return K_ERR_BAD_ARGS;
    hd_state* s = find_state(module_name);
    if (!s) return K_ERR_NO_SUCH_MODULE;
    /* Free old buffer if we owned it */
    if (s->owns_pixels) { free(s->cfg.pixels); s->owns_pixels = 0; }
    s->cfg = *cfg;
    if (s->cfg.width  <= 0) s->cfg.width  = 320;
    if (s->cfg.height <= 0) s->cfg.height = 240;
    if (s->cfg.backend == HOST_DRAW_BACKEND_FRAMEBUFFER && !s->cfg.pixels) {
        size_t n = (size_t)s->cfg.width * s->cfg.height * 4;
        s->cfg.pixels = calloc(1, n);
        if (!s->cfg.pixels) return K_ERR_OOM;
        s->owns_pixels = 1;
    }
    return K_OK;
}

void host_draw_shutdown(kernel_t* k, const char* module_name) {
    if (!module_name) return;
    hd_state** pp = &g_states;
    while (*pp) {
        if (!strcmp((*pp)->module_name, module_name)) {
            hd_state* dead = *pp;
            *pp = dead->next;
            if (k) kernel_unregister_module(k, module_name);
            if (dead->owns_pixels) free(dead->cfg.pixels);
            free(dead->entries);
            free(dead->module_name);
            free(dead);
            return;
        }
        pp = &(*pp)->next;
    }
}

const uint8_t* host_draw_pixels(const char* module_name) {
    hd_state* s = find_state(module_name);
    if (!s || s->cfg.backend != HOST_DRAW_BACKEND_FRAMEBUFFER) return NULL;
    return s->cfg.pixels;
}
int host_draw_get_width(const char* module_name) {
    hd_state* s = find_state(module_name);
    return s ? s->cfg.width : 0;
}
int host_draw_get_height(const char* module_name) {
    hd_state* s = find_state(module_name);
    return s ? s->cfg.height : 0;
}

int host_draw_save_ppm(const char* module_name, const char* path) {
    hd_state* s = find_state(module_name);
    if (!s || s->cfg.backend != HOST_DRAW_BACKEND_FRAMEBUFFER) return -1;
    if (!s->cfg.pixels) return -1;
    FILE* fp = fopen(path, "wb");
    if (!fp) return -1;
    fprintf(fp, "P6\n%d %d\n255\n", s->cfg.width, s->cfg.height);
    /* PPM is RGB, no alpha — strip the A channel */
    for (int y = 0; y < s->cfg.height; y++) {
        for (int x = 0; x < s->cfg.width; x++) {
            const uint8_t* p = s->cfg.pixels + (y * s->cfg.width + x) * 4;
            fputc(p[0], fp); fputc(p[1], fp); fputc(p[2], fp);
        }
    }
    fclose(fp);
    return 0;
}

/* Returns 1 (and clears the flag) if a module called host_draw_present
 * since the last check. The platform loop copies the canvas to the
 * display only then. */
/* The part of the canvas drawn since the last call, [x0,x1) x [y0,y1);
 * 0 if nothing was drawn. Clears it. */
int host_draw_take_dirty(const char* module_name, int* x0, int* y0, int* x1, int* y1) {
    hd_state* s = find_state(module_name);
    if (!s || s->dirty_x1 <= s->dirty_x0 || s->dirty_y1 <= s->dirty_y0) return 0;
    *x0 = s->dirty_x0; *y0 = s->dirty_y0; *x1 = s->dirty_x1; *y1 = s->dirty_y1;
    s->dirty_x0 = s->dirty_y0 = s->dirty_x1 = s->dirty_y1 = 0;
    return 1;
}

int host_draw_take_present(const char* module_name) {
    hd_state* s = find_state(module_name);
    if (!s || !s->present) return 0;
    s->present = 0;
    return 1;
}
