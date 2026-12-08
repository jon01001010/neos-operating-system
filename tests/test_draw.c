/* test_draw.c — the drawing service draws exactly what it drew before.
 *
 * host/host_draw.c fills pixels with whole 32-bit words, row spans for
 * the polygon clip and an exact division-free alpha blend. This test
 * drives the real service (through the kernel, as a program does) with
 * a fixed sequence of drawing calls — rects opaque and translucent,
 * clipped, with an origin and a limit, inside polygon clips, thousands
 * of rects in host_draw_rects calls, pixel blocks, text in several
 * faces and scales, lines, circles, triangles, rounded rects, clears —
 * and hashes the whole canvas and the dirty rectangle after every call.
 * The expected hashes below were made by the drawing code before it was
 * made faster (per-byte writes, a polygon test per pixel, `/ 255`), so
 * equal hashes mean byte-identical canvases and dirty rectangles.
 *
 * It also checks the blend against `(c*a + d*(255-a)) / 255` for every
 * c, d and a.
 *
 *   test_draw            run the checks
 *   test_draw -v         print the hash after every call too
 *   test_draw -g         print the section hashes as C (to regenerate)
 *   test_draw -bench     time fills (rough, for comparing builds)
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "kernel.h"
#include "host_draw.h"
#include "host_draw_blend.h"

#define FB_W 333
#define FB_H 217

static kernel_t* g_k;
static uint8_t*  g_fb;
static uint8_t   g_mem[1 << 20];          /* the "program's" memory */
static int       g_verbose;

static int mem_read(void* user, uint32_t addr, uint8_t* buf, size_t max, size_t* out) {
    (void)user;
    if (addr >= sizeof g_mem) { *out = 0; return -1; }
    size_t n = sizeof g_mem - addr;
    if (n > max) n = max;
    memcpy(buf, g_mem + addr, n);
    *out = n;
    return 0;
}

static uint32_t g_rng = 0x9e3779b9u;
static uint32_t rnd(void) {
    g_rng ^= g_rng << 13; g_rng ^= g_rng >> 17; g_rng ^= g_rng << 5;
    return g_rng;
}
static int rr(int lo, int hi) { return lo + (int)(rnd() % (uint32_t)(hi - lo + 1)); }

/* ─── Hash of the canvas and the dirty rectangle ─────────────────────── */

static uint64_t g_hash, g_ops;
static uint64_t mix(uint64_t h, uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    h *= 0xff51afd7ed558ccdull;
    return h ^ (h >> 29);
}
static void after(const char* fn) {
    uint64_t h = 1469598103934665603ull;
    const uint8_t* p = g_fb;
    for (size_t i = 0; i < (size_t)FB_W * FB_H * 4; i += 8) {
        uint64_t v; memcpy(&v, p + i, 8 <= FB_W * FB_H * 4 - i ? 8 : 4);
        h = mix(h, v);
    }
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    int d = host_draw_take_dirty("host_draw", &x0, &y0, &x1, &y1);
    h = mix(h, (uint64_t)d << 60 ^ (uint64_t)(uint16_t)x0 << 48 ^ (uint64_t)(uint16_t)y0 << 32 ^
               (uint64_t)(uint16_t)x1 << 16 ^ (uint64_t)(uint16_t)y1);
    g_hash = mix(g_hash, h);
    if (g_verbose) printf("%6llu %-24s %016llx\n", (unsigned long long)g_ops, fn, (unsigned long long)h);
    g_ops++;
}

static void call(const char* fn, int n, int a0, int a1, int a2, int a3, int a4, int a5) {
    wasm_val v[6];
    int a[6] = { a0, a1, a2, a3, a4, a5 };
    for (int i = 0; i < 6; i++) { v[i].t = WT_I32; v[i].v.i32 = a[i]; }
    char name[64];
    snprintf(name, sizeof name, "host_draw_%s", fn);
    if (kernel_call(g_k, "host_draw", name, v, n, NULL) != K_OK) {
        printf("FAIL: host_draw has no %s\n", name);
        exit(1);
    }
    after(fn);
}
#define C1(f, a)                call(f, 1, a, 0, 0, 0, 0, 0)
#define C2(f, a, b)             call(f, 2, a, b, 0, 0, 0, 0)
#define C3(f, a, b, c)          call(f, 3, a, b, c, 0, 0, 0)
#define C4(f, a, b, c, d)       call(f, 4, a, b, c, d, 0, 0)
#define C5(f, a, b, c, d, e)    call(f, 5, a, b, c, d, e, 0)
#define C6(f, a, b, c, d, e, g) call(f, 6, a, b, c, d, e, g)

static void put32(uint32_t addr, int32_t v) {
    g_mem[addr] = (uint8_t)v; g_mem[addr + 1] = (uint8_t)(v >> 8);
    g_mem[addr + 2] = (uint8_t)(v >> 16); g_mem[addr + 3] = (uint8_t)(v >> 24);
}

/* the program's memory: a string, a font face, pixel blocks, rects */
#define M_STR   0x100
#define M_FACE  0x200
#define M_PIX   0x1000
#define M_RECTS 0x40000
static void fill_mem(void) {
    const char* str = "Hello, NEos! {}[]|~ 0123456789 the quick brown fox";
    memcpy(g_mem + M_STR, str, strlen(str) + 1);
    for (int i = 0; i < 95 * 16; i++) g_mem[M_FACE + i] = (uint8_t)rnd();
    for (int i = 0; i < 64 * 64; i++) {          /* a 64x64 block, alphas of all kinds */
        uint32_t v = rnd();
        int k = i % 5;
        uint8_t a = k == 0 ? 0 : k == 1 ? 255 : k == 2 ? 1 : k == 3 ? 254 : (uint8_t)(v >> 24);
        g_mem[M_PIX + i * 4] = (uint8_t)v;
        g_mem[M_PIX + i * 4 + 1] = (uint8_t)(v >> 8);
        g_mem[M_PIX + i * 4 + 2] = (uint8_t)(v >> 16);
        g_mem[M_PIX + i * 4 + 3] = a;
    }
}
static void make_rects(int n, int maxw, int maxh) {
    for (int i = 0; i < n; i++) {
        uint32_t r = M_RECTS + (uint32_t)i * 20;
        put32(r, rr(-40, FB_W + 20));
        put32(r + 4, rr(-40, FB_H + 20));
        put32(r + 8, rr(-3, maxw));
        put32(r + 12, rr(-3, maxh));
        put32(r + 16, (int32_t)(rnd() & 0xffffff));
    }
}

/* ─── The sections ───────────────────────────────────────────────────── */

static void reset(void) {
    C4("limit", 0, 0, 0, 0);
    C4("clip", 0, 0, 0, 0);
    C2("origin", 0, 0);
    C5("clip_poly", 0, 0, 0, 0, 0);
    C1("alpha", 255);
    C1("text_scale", 1);
    C1("face", 0);
}

static void prims(void) {
    static const int alphas[] = { 255, 0, 1, 77, 128, 200, 254 };
    for (unsigned ai = 0; ai < sizeof alphas / sizeof alphas[0]; ai++) {
        C1("alpha", alphas[ai]);
        C3("fill", rr(0, 255), rr(0, 255), rr(0, 255));
        C4("rect", rr(-50, FB_W), rr(-50, FB_H), rr(-5, 200), rr(-5, 150));
        C4("rect", 0, 0, 1, 1);
        C4("rect", FB_W - 3, FB_H - 2, 10, 10);
        C4("rect", rr(0, FB_W), rr(0, FB_H), 1, rr(1, 80));
        C4("rect", rr(0, FB_W), rr(0, FB_H), rr(1, 80), 1);
        C5("rrect", rr(-20, FB_W), rr(-20, FB_H), rr(0, 120), rr(0, 90), rr(0, 30));
        C3("circle", rr(-20, FB_W + 20), rr(-20, FB_H + 20), rr(-1, 60));
        C3("circle", rr(0, FB_W), rr(0, FB_H), 0);
        C3("circle", rr(0, FB_W), rr(0, FB_H), 1);
        C3("stroke_color", rr(0, 255), rr(0, 255), rr(0, 255));
        C1("stroke", rr(0, 5));
        C3("circle_stroke", rr(-20, FB_W + 20), rr(-20, FB_H + 20), rr(0, 60));
        C4("line", rr(-30, FB_W + 30), rr(-30, FB_H + 30), rr(-30, FB_W + 30), rr(-30, FB_H + 30));
        C4("rect_stroke", rr(-20, FB_W), rr(-20, FB_H), rr(-2, 150), rr(-2, 100));
        C6("tri", rr(-20, FB_W + 20), rr(-20, FB_H + 20), rr(-20, FB_W + 20),
                  rr(-20, FB_H + 20), rr(-20, FB_W + 20), rr(-20, FB_H + 20));
        C2("pixel", rr(-2, FB_W + 1), rr(-2, FB_H + 1));
        C3("hsl", rr(-400, 400), rr(0, 100), rr(0, 100));
        C2("pixel", rr(0, FB_W - 1), rr(0, FB_H - 1));
        C1("text_scale", rr(1, 3));
        C1("face", rr(0, 2));
        C4("text", rr(-20, FB_W), rr(-20, FB_H), 12, (int)rnd());
        C3("textnum", rr(-20, FB_W), rr(-20, FB_H), rr(-100000, 100000));
        C3("str", rr(-200, FB_W), rr(-20, FB_H), M_STR);
        C1("text_scale", 1);
        C3("str", rr(-200, FB_W), rr(-20, FB_H), M_STR);
        C5("poly", rr(0, FB_W), rr(0, FB_H), rr(0, 80), rr(0, 80), rr(0, 30));
        C6("pixels", M_PIX, rr(1, 64), rr(1, 64), rr(-40, FB_W), rr(-40, FB_H), rr(0, 4));
        C6("pixels", M_PIX, 64, 64, rr(-40, FB_W), rr(-40, FB_H), 1);
        make_rects(300, 40, 40);
        C2("rects", M_RECTS, 300);
        C4("rect", rr(-50, FB_W), rr(-50, FB_H), rr(-5, 200), rr(-5, 150));
    }
    C1("alpha", 255);
}

static void sec_clear(void) {
    C3("clear", 10, 20, 30);
    C3("fill", 200, 100, 50);
    C4("rect", 10, 10, 50, 40);
    C1("alpha", 100);
    C4("rect", 30, 30, 50, 40);
    C1("alpha", 255);
    C4("clip", 20, 25, 100, 70);
    C3("clear", 1, 2, 3);
    C4("clip", -10, -10, 50, 50);
    C3("clear", 250, 251, 252);
    C4("clip", 0, 0, 0, 0);
}

static void sec_plain(void) { prims(); }

static void sec_clipped(void) {
    C4("clip", 17, 23, 201, 133);
    C2("origin", 13, -7);
    prims();
    C4("clip", 300, 200, 100, 100);
    C2("origin", -50, 40);
    prims();
    C4("clip", 0, 0, 0, 0);
    C2("origin", 0, 0);
}

static void sec_limit(void) {
    C4("limit", 40, 30, 180, 140);
    C3("clear", 9, 8, 7);
    C4("clip", 0, 0, 400, 400);
    prims();
    C4("clip", 60, 50, 30, 30);
    prims();
    C4("limit", 0, 0, 0, 0);
}

static void sec_poly(void) {
    static const int sides[] = { 3, 4, 5, 6, 7, 8, 12, 24, 30 };
    for (unsigned i = 0; i < sizeof sides / sizeof sides[0]; i++) {
        C5("clip_poly", rr(0, FB_W), rr(0, FB_H), rr(20, 150), rr(20, 120), sides[i]);
        prims();
    }
    /* small and degenerate polygons: every point the same, a line */
    C5("clip_poly", 100, 100, 0, 0, 5);
    prims();
    C5("clip_poly", 100, 100, 40, 0, 6);
    prims();
    C5("clip_poly", 100, 100, 0, 40, 4);
    prims();
    C5("clip_poly", 150, 90, 1, 1, 3);
    prims();
    C5("clip_poly", 150, 90, 2, 3, 7);
    prims();
    C5("clip_poly", -100, -100, 50, 50, 8);       /* off the canvas */
    prims();
    C5("clip_poly", 160, 100, 2000, 2000, 6);     /* bigger than the canvas */
    prims();
    /* with an origin and a clip too */
    C2("origin", 21, 9);
    C4("clip", 30, 20, 250, 160);
    C5("clip_poly", 120, 80, 100, 70, 9);
    prims();
    C3("clear", 1, 1, 1);
    C5("clip_poly", 0, 0, 0, 0, 0);
    C4("clip", 0, 0, 0, 0);
    C2("origin", 0, 0);
}

static void sec_rects(void) {
    C1("alpha", 255);
    make_rects(4096, 12, 12);
    C2("rects", M_RECTS, 4096);
    make_rects(4096, 300, 3);
    C2("rects", M_RECTS, 4096);
    C2("rects", M_RECTS, 0);
    C2("rects", M_RECTS, 4097);
    C2("rects", M_RECTS, -1);
    C1("alpha", 90);
    make_rects(2000, 30, 30);
    C2("rects", M_RECTS, 2000);
    C5("clip_poly", 160, 110, 120, 90, 7);
    C2("rects", M_RECTS, 2000);
    C1("alpha", 255);
    C2("rects", M_RECTS, 2000);
    C5("clip_poly", 0, 0, 0, 0, 0);
    C2("rects", (int)sizeof g_mem - 30, 3);       /* past the memory's end */
    /* 100 records before the memory's end, 200 asked for: the first 64 */
    C1("alpha", 255);
    make_rects(100, 50, 50);
    memcpy(g_mem + sizeof g_mem - 2000, g_mem + M_RECTS, 2000);
    C2("rects", (int)sizeof g_mem - 2000, 200);
}

static void sec_fuzz(void) {
    for (int i = 0; i < 150; i++) {
        switch (rr(0, 9)) {
        case 0: C1("alpha", rr(-10, 270)); break;
        case 1: C4("clip", rr(-30, FB_W), rr(-30, FB_H), rr(-10, 300), rr(-10, 200)); break;
        case 2: C2("origin", rr(-60, 60), rr(-60, 60)); break;
        case 3: if (rr(0, 3) == 0) C5("clip_poly", rr(0, FB_W), rr(0, FB_H), rr(0, 200),
                                      rr(0, 200), rr(0, 10));
                else C5("clip_poly", 0, 0, 0, 0, 0);
                break;
        case 4: C4("limit", rr(-20, FB_W), rr(-20, FB_H), rr(-10, 300), rr(-10, 200)); break;
        case 5: C3("clear", rr(0, 255), rr(0, 255), rr(0, 255)); break;
        default: prims(); break;
        }
    }
}

static const struct { const char* name; void (*fn)(void); } g_secs[] = {
    { "clear",   sec_clear   },
    { "plain",   sec_plain   },
    { "clipped", sec_clipped },
    { "limit",   sec_limit   },
    { "poly",    sec_poly    },
    { "rects",   sec_rects   },
    { "fuzz",    sec_fuzz    },
};
#define N_SECS (int)(sizeof g_secs / sizeof g_secs[0])

/* made by the drawing code before it was made faster (test_draw -g) */
static const uint64_t g_want[N_SECS] = {
    0x9824ee03e0564affull, /* clear */
    0xd9705ee6e54f340bull, /* plain */
    0x3124b1e4670604c1ull, /* clipped */
    0xd9c705cecf730d64ull, /* limit */
    0xa485f47eb16cf715ull, /* poly */
    0xb88583222e51354cull, /* rects */
    0xb9bbfb4bd49660a0ull, /* fuzz */
};

/* ─── The blend, against `/ 255`, for every input ────────────────────── */

static int check_blend(void) {
    for (int a = 0; a < 256; a++) {
        int ia = 255 - a;
        for (int c = 0; c < 256; c++) {
            /* c in the red and blue lanes, 255 - c in green */
            uint32_t src_rb = ((uint32_t)c | (uint32_t)(255 - c) << 16) * (uint32_t)a;
            uint32_t src_g = (uint32_t)(c ^ 0x5a) * (uint32_t)a;
            for (int d = 0; d < 256; d++) {
                uint32_t dst = (uint32_t)d | (uint32_t)(d ^ 0xa5) << 8 | (uint32_t)(255 - d) << 16 |
                               (uint32_t)(d & 0x3f) << 24;
                uint32_t got = hd_blend(dst, src_rb, src_g, (uint32_t)ia);
                uint32_t want = (uint32_t)((c * a + d * ia) / 255) |
                                (uint32_t)(((c ^ 0x5a) * a + (d ^ 0xa5) * ia) / 255) << 8 |
                                (uint32_t)(((255 - c) * a + (255 - d) * ia) / 255) << 16 |
                                0xff000000u;
                hd_v4 dst4 = { dst, dst ^ 0x5a3cc3a5u, ~dst, dst ^ 0x00ff00ffu };
                hd_v4 got4 = hd_blend4(dst4, src_rb, src_g, (uint32_t)ia);
                for (int l = 0; l < 4; l++)
                    if (got4[l] != hd_blend(dst4[l], src_rb, src_g, (uint32_t)ia)) {
                        printf("FAIL: blend4 c=%d d=%d a=%d\n", c, d, a);
                        return 1;
                    }
                if (got != want) {
                    printf("FAIL: blend c=%d d=%d a=%d gives %08x, expected %08x\n",
                           c, d, a, got, want);
                    return 1;
                }
            }
        }
    }
    for (uint32_t x = 0; x <= 255u * 255u; x++)
        if (hd_div255x2(x | x << 16) != ((x / 255) | (x / 255) << 16)) {
            printf("FAIL: x / 255 for x = %u\n", x);
            return 1;
        }
    printf("  blend: equal to (c*a + d*(255-a)) / 255 for every c, d, a\n");
    return 0;
}

/* ─── A rough timing of fills ────────────────────────────────────────── */

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + t.tv_nsec * 1e-9;
}
static void bench(void) {
    int sv = g_verbose; g_verbose = 0;
    wasm_val v[4];
    for (int i = 0; i < 4; i++) v[i].t = WT_I32;
    const char* what[] = { "opaque small rects (6x6)", "alpha small rects (6x6)",
                           "opaque big rects (200x100)", "alpha big rects (200x100)",
                           "host_draw_rects 4096 of 3x8" };
    for (int k = 0; k < 5; k++) {
        v[0].v.i32 = k & 1 ? 128 : 255;
        kernel_call(g_k, "host_draw", "host_draw_alpha", v, 1, NULL);
        int big = k == 2 || k == 3;
        int iters = k == 4 ? 300 : big ? 20000 : 1000000;
        if (k == 4) {
            for (int i = 0; i < 4096; i++) {
                uint32_t r = M_RECTS + (uint32_t)i * 20;
                put32(r, (i * 3) % FB_W); put32(r + 4, (i / 100) * 5 % FB_H);
                put32(r + 8, 3); put32(r + 12, 8); put32(r + 16, i * 77);
            }
        }
        double t0 = now();
        for (int i = 0; i < iters; i++) {
            if (k == 4) {
                v[0].v.i32 = M_RECTS; v[1].v.i32 = 4096;
                kernel_call(g_k, "host_draw", "host_draw_rects", v, 2, NULL);
            } else {
                v[0].v.i32 = (i * 7) % (FB_W - 200); v[1].v.i32 = (i * 3) % (FB_H - 100);
                v[2].v.i32 = big ? 200 : 6; v[3].v.i32 = big ? 100 : 6;
                kernel_call(g_k, "host_draw", "host_draw_rect", v, 4, NULL);
            }
        }
        double t = now() - t0;
        long px = k == 4 ? 4096L * 24 * iters : (long)iters * (big ? 20000 : 36);
        printf("  %-28s %8.1f ms  %7.1f Mpixel/s\n", what[k], t * 1e3, px / t / 1e6);
    }
    g_verbose = sv;
}

int main(int argc, char** argv) {
    int gen = 0, do_bench = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) g_verbose = 1;
        else if (!strcmp(argv[i], "-g")) gen = 1;
        else if (!strcmp(argv[i], "-bench")) do_bench = 1;
    }
    g_fb = calloc((size_t)FB_W * FB_H, 4);
    g_k = kernel_create();
    host_draw_config dc;
    memset(&dc, 0, sizeof dc);
    dc.backend = HOST_DRAW_BACKEND_FRAMEBUFFER;
    dc.width = FB_W; dc.height = FB_H; dc.pixels = g_fb;
    dc.mem_read = mem_read;
    if (!g_fb || !g_k || host_draw_register(g_k, "host_draw", &dc) != K_OK) {
        printf("cannot start host_draw\n");
        return 1;
    }
    if (do_bench) { bench(); return 0; }

    fill_mem();
    { wasm_val v[2]; v[0].t = v[1].t = WT_I32;      /* faces 1 and 2 */
      v[0].v.i32 = 1; v[1].v.i32 = M_FACE;
      kernel_call(g_k, "host_draw", "host_draw_font_define", v, 2, NULL);
      v[0].v.i32 = 2; v[1].v.i32 = M_FACE + 7;
      kernel_call(g_k, "host_draw", "host_draw_font_define", v, 2, NULL); }

    int fail = 0;
    printf("drawing:\n");
    for (int i = 0; i < N_SECS; i++) {
        g_hash = 0;
        uint64_t ops0 = g_ops;
        reset();
        g_secs[i].fn();
        if (gen) { printf("    0x%016llxull, /* %s */\n", (unsigned long long)g_hash, g_secs[i].name); continue; }
        if (g_hash != g_want[i]) {
            printf("  FAIL: %-8s %6llu calls: hash %016llx, expected %016llx\n", g_secs[i].name,
                   (unsigned long long)(g_ops - ops0), (unsigned long long)g_hash,
                   (unsigned long long)g_want[i]);
            fail++;
        } else {
            printf("  %-8s %6llu calls: canvas and dirty rectangle as before\n", g_secs[i].name,
                   (unsigned long long)(g_ops - ops0));
        }
    }
    if (!gen && check_blend()) fail++;
    if (fail) { printf("test_draw: %d failed\n", fail); return 1; }
    if (!gen) printf("test_draw: all passed\n");
    return 0;
}
