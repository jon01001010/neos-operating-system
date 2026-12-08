/* test_pngfile.c: the PNG decoder (png.nb) on real PNG files, through
 * the real parser and interpreter. A picture module is played here: its
 * block `image` is the hex text of a file in tests/png/ (64 digits a
 * line, as wrap.nb and tools/png2nb.py write it), served a piece at a
 * time by host_data_read_at. tests/png/cases.txt (made with the files by
 * tests/png/make_pngs.py) lists each test: the file, the rectangle, the
 * footer's max_pixels, and the s, size and pixels expected (each s x s
 * square averaged, from PIL's decoding), or the status and the words a
 * refused picture must give. The pixels drawn must match within 1.
 * Also: a picture kept is drawn again without decoding, the text split
 * over the old blocks image, image2, image3 (in the middle of a byte),
 * a file cut short, no block image, the memory at rest and after.
 * png_paint_blend: every opaque pixel drawn (as rectangles of runs, or
 * as lines for a picture of too many runs) equals rgb + alpha * (pixel
 * - rgb) / 1000 rounded half to even, at several alphas.
 *
 * `pngfiletest png.nb DIR FILE.png W H [OUT.rgba]` only decodes FILE for
 * a W x H rectangle, says how many instructions and pages it took and
 * writes what was drawn to OUT.rgba. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"
static nb_program* P;
static int fails;
#define CHECK(c, what) do { int ok_ = (c); printf("  %-66s %s\n", what, ok_ ? "OK" : "FAILED"); if (!ok_) fails++; } while (0)
#define ARGS(k) (void)u; *sp -= k; int32_t* a = st + *sp
#define RET(v) do { st[(*sp)++] = (v); return 0; } while (0)
static const char* dir;
static char* hex;            /* the picture module's text, in blocks */
static long hexn;
static long cut[3];          /* where the blocks image, image2, image3 end */
static int nblk;
static int maxpix = 307200;
static char said[256];
static uint8_t* px;          /* the last pixels drawn */
static int pw, ph, px_x, px_y, draws, max_insns;

static void rds(uint32_t addr, char* out, int max) {
    size_t got = 0; nb_program_mem_read(P, addr, (uint8_t*)out, (size_t)max, &got);
    out[max - 1] = 0; out[strnlen(out, (size_t)max - 1)] = 0;
}
static int h_read_at(void* u, int32_t* st, int* sp) {
    ARGS(5); char mod[64], blk[24]; rds((uint32_t)a[0], mod, 64); rds((uint32_t)a[1], blk, 24);
    int b = -1;
    if (!strcmp(blk, "image")) b = 0;
    else if (!strncmp(blk, "image", 5) && blk[5] >= '2' && blk[5] <= '8' && !blk[6]) b = blk[5] - '1';
    if (!hex || strcmp(mod, "picture") || b < 0 || b >= nblk) RET(-1);
    long from = b ? cut[b - 1] : 0, len = cut[b] - from;
    long off = a[2], n = a[4];
    if (off >= len) RET(0);
    if (n > len - off) n = len - off;
    nb_program_mem_write(P, (uint32_t)a[3], (const uint8_t*)hex + from + off, (size_t)n);
    RET((int32_t)n);
}
static int h_copy(void* u, int32_t* st, int* sp) {
    ARGS(3); size_t got = 0; uint8_t* t = malloc((size_t)a[2] + 1);
    nb_program_mem_read(P, (uint32_t)a[1], t, (size_t)a[2], &got);
    nb_program_mem_write(P, (uint32_t)a[0], t, got);
    free(t); RET(a[2]);
}
static int h_get(void* u, int32_t* st, int* sp) {
    ARGS(3); char key[24]; rds((uint32_t)a[1], key, 24);
    RET(!strcmp(key, "max_pixels") ? maxpix : a[2]);
}
static int h_time(void* u, int32_t* st, int* sp) { ARGS(0); (void)a; static int t; t += 10; RET(t); }
static int h_fill(void* u, int32_t* st, int* sp) { ARGS(3); (void)a; return 0; }
static int h_str(void* u, int32_t* st, int* sp) { ARGS(3); rds((uint32_t)a[2], said, sizeof said); return 0; }
static int h_pixels(void* u, int32_t* st, int* sp) {
    ARGS(6); size_t got = 0;
    pw = a[1]; ph = a[2]; px_x = a[3]; px_y = a[4]; draws++;
    free(px); px = malloc((size_t)pw * ph * 4);
    nb_program_mem_read(P, (uint32_t)a[0], px, (size_t)pw * ph * 4, &got);
    return 0;
}

static uint8_t* load(const char* name, long* n) {
    char path[512]; snprintf(path, sizeof path, "%s/%s", dir, name);
    if (name[0] == '/') snprintf(path, sizeof path, "%s", name);
    FILE* f = fopen(path, "rb"); if (!f) { printf("  no %s\n", path); fails++; *n = 0; return 0; }
    fseek(f, 0, SEEK_END); *n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t* b = malloc((size_t)*n + 1); *n = (long)fread(b, 1, (size_t)*n, f); fclose(f); return b;
}
static void forget(void) { nb_interp_opts o = { 0 }; nb_interp_call(P, "png_forget", 0, 0, &o); }
/* the picture module's block: the file as hex text, 64 digits a line */
static void picture(const char* png) {
    long n; uint8_t* b = load(png, &n);
    free(hex); hex = malloc((size_t)n * 2 + (size_t)n / 32 + 2); hexn = 0;
    for (long i = 0; i < n; i++) {
        hexn += sprintf(hex + hexn, "%02x", b[i]);
        if (i % 32 == 31 && i + 1 < n) hex[hexn++] = '\n';
    }
    free(b);
    nblk = 1; cut[0] = hexn;
    forget();
}
static int stat(int i) { nb_interp_opts o = { 0 }; int32_t v = i; return nb_interp_call(P, "png_stat", &v, 1, &o).value; }
static int insns;
static int paint(int w, int h) {
    /* the kernel puts the caller's string in the top 16 KB */
    uint32_t at = (uint32_t)nb_program_mem_size(P) - 16384;
    nb_program_mem_write(P, at, (const uint8_t*)"picture", 8);
    int32_t args[5] = { (int32_t)at, 10, 20, w, h };
    nb_interp_opts o = { 0 }; o.instructions_max = 2000000000;
    said[0] = 0; draws = 0;
    nb_interp_result r = nb_interp_call(P, "png_paint", args, 5, &o);
    if (r.trapped) { printf("  trap in png_paint: %s\n", o.trap_msg); fails++; }
    insns = r.insn_count;
    if (insns > max_insns) max_insns = insns;
    return r.value;
}
/* the largest difference between the pixels drawn and the .rgba file */
static int compare(const char* refname) {
    long n; uint8_t* ref = load(refname, &n);
    if (!ref || !px || n != (long)pw * ph * 4) { printf("  %s: %ld bytes, drawn %dx%d\n", refname, n, pw, ph); free(ref); return 999; }
    int worst = 0;
    for (long i = 0; i < n; i++) { int d = abs(ref[i] - px[i]); if (d > worst) worst = d; }
    free(ref);
    return worst;
}

/* a canvas for png_paint_blend: lines (host_draw_pixels) and runs
 * (host_draw_rects) land here */
#define CW 1200
#define CH 1000
static uint8_t canvas[CW * CH * 3];
static int rects_calls, pixels_rows;
static void put(int x, int y, int r, int g, int b) {
    if (x < 0 || y < 0 || x >= CW || y >= CH) return;
    uint8_t* d = canvas + ((size_t)y * CW + x) * 3; d[0] = (uint8_t)r; d[1] = (uint8_t)g; d[2] = (uint8_t)b;
}
static int h_pixels_c(void* u, int32_t* st, int* sp) {
    int keep = *sp;
    h_pixels(u, st, sp);
    int32_t* a = st + (keep - 6);
    int s = a[5] < 1 ? 1 : a[5];
    for (int yy = 0; yy < ph; yy++)
        for (int xx = 0; xx < pw; xx++) {
            uint8_t* q = px + ((size_t)yy * pw + xx) * 4;
            if (q[3] != 255) continue;
            for (int dy = 0; dy < s; dy++) for (int dx = 0; dx < s; dx++)
                put(a[3] + xx * s + dx, a[4] + yy * s + dy, q[0], q[1], q[2]);
        }
    pixels_rows += ph;
    return 0;
}
static int h_rects(void* u, int32_t* st, int* sp) {
    ARGS(2); size_t got = 0;
    int32_t* r = malloc((size_t)a[1] * 20);
    nb_program_mem_read(P, (uint32_t)a[0], (uint8_t*)r, (size_t)a[1] * 20, &got);
    for (int i = 0; i < a[1]; i++) {
        int32_t* e = r + i * 5;
        for (int y = e[1]; y < e[1] + e[3]; y++)
            for (int x = e[0]; x < e[0] + e[2]; x++)
                put(x, y, (e[4] >> 16) & 255, (e[4] >> 8) & 255, e[4] & 255);
    }
    free(r); rects_calls++;
    return 0;
}
static int blend_one(int c, int base, int alpha) {
    int q = alpha * (c - base);
    int v = q >= 0 ? q / 1000 : -((-q + 999) / 1000);
    int r = q - v * 1000;
    if (r > 500 || (r == 500 && (v & 1))) v++;
    v += base;
    return v < 0 ? 0 : v > 255 ? 255 : v;
}
/* png_paint_blend of the picture at its own size at 10, 20; the worst
 * difference from the formula over the opaque pixels (-1: none drawn) */
static int blend_check(int alpha, int rgb, int* compared) {
    nb_interp_opts o0 = { 0 };
    uint32_t at = (uint32_t)nb_program_mem_size(P) - 16384;
    nb_program_mem_write(P, at, (const uint8_t*)"picture", 8);
    int32_t v = (int32_t)at;
    nb_interp_call(P, "png_open", &v, 1, &o0);
    int w = stat(11), h = stat(12), worst = 0;
    memset(canvas, 7, sizeof canvas);
    int32_t args[7] = { (int32_t)at, 10, 20, w, h, alpha, rgb };
    nb_interp_opts o = { 0 }; o.instructions_max = 2000000000;
    nb_interp_result r = nb_interp_call(P, "png_paint_blend", args, 7, &o);
    if (r.trapped) { printf("  trap in png_paint_blend: %s\n", o.trap_msg); fails++; return 999; }
    insns = r.insn_count;
    *compared = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int32_t xy[2] = { x, y };
            nb_interp_opts o2 = { 0 };
            uint32_t p = (uint32_t)nb_interp_call(P, "png_pixel", xy, 2, &o2).value;
            if ((p & 255) != 255) continue;
            const uint8_t* d = canvas + ((size_t)(20 + y) * CW + 10 + x) * 3;
            for (int c = 0; c < 3; c++) {
                int e = blend_one((int)(p >> (24 - 8 * c)) & 255, (rgb >> (16 - 8 * c)) & 255, alpha);
                int dd = abs(e - d[c]);
                if (dd > worst) worst = dd;
            }
            (*compared)++;
        }
    return worst;
}

static void run_cases(void) {
    long n; char* t = (char*)load("cases.txt", &n);
    if (!t) return;
    t[n] = 0;
    for (char* line = strtok(t, "\n"); line; line = strtok(NULL, "\n")) {
        char file[64], rest[128], what[200]; int rw, rh, mp, s, ow, oh;
        if (sscanf(line, "%63s %d %d %d %d %127[^\n]", file, &rw, &rh, &mp, &s, rest) != 6) continue;
        picture(file);
        maxpix = mp;
        int got_h = paint(rw, rh);
        if (s < 0) {
            snprintf(what, sizeof what, "%-12s in %dx%d: status %d, \"%s\"", file, rw, rh, stat(0), said);
            CHECK(stat(0) == s && !strcmp(said, rest) && draws == 0, what);
            continue;
        }
        char ref[64];
        sscanf(rest, "%d %d %63s", &ow, &oh, ref);
        int worst = compare(ref);
        snprintf(what, sizeof what, "%-12s in %dx%d: 1/%d, %dx%d, worst %d, %d instr.",
                 file, rw, rh, stat(10), pw, ph, worst, insns);
        CHECK(stat(0) == 1 && stat(10) == s && pw == ow && ph == oh && got_h >= oh && worst <= 1, what);
    }
    maxpix = 307200;
    free(t);
}

int main(int argc, char** argv) {
    if (argc < 3) { printf("usage: pngfiletest png.nb tests/png\n"); return 2; }
    dir = argv[2];
    FILE* f = fopen(argv[1], "rb"); static char src[1 << 20]; size_t n = fread(src, 1, sizeof src - 1, f); src[n] = 0; fclose(f);
    nb_module* m = nb_parse(src, argv[1]);
    if (!m || nb_module_error_count(m)) {
        printf("%s: parse error line %d: %s\n", argv[1], m ? nb_module_error(m, 0)->line : 0,
               m ? nb_module_error(m, 0)->message : "?");
        return 1;
    }
    nb_bytecode* bc = nb_emit_bytecode(m, 1);
    nb_host_binding hb[] = {
        { "host_data_read_at", 5, 1, h_read_at, 0 }, { "host_mem_copy", 3, 1, h_copy, 0 },
        { "host_cas10_get", 3, 1, h_get, 0 }, { "host_time_ms", 0, 1, h_time, 0 },
        { "host_draw_fill", 3, 0, h_fill, 0 }, { "host_draw_str", 3, 0, h_str, 0 },
        { "host_draw_pixels", 6, 0, h_pixels_c, 0 }, { "host_draw_rects", 2, 0, h_rects, 0 },
    };
    P = nb_program_link(bc, hb, 8);
    if (!P) { printf("link failed\n"); return 1; }
    const nb_meta* meta = nb_module_meta(m); if (meta && meta->memory > 0) nb_program_set_initial_pages(P, meta->memory);
    int rest = (int)(nb_program_mem_size(P) / 65536);
    if (argc >= 6) {                 /* measure one file */
        picture(argv[3]);
        int hh = paint(atoi(argv[4]), atoi(argv[5]));
        printf("%s: status %d, %dx%d at 1/%d -> %dx%d, %d instructions, %d pages at rest, %d after\n",
               argv[3], stat(0), stat(1), stat(2), stat(10), stat(11), hh, insns, rest, stat(13));
        if (argc >= 7 && px) {
            FILE* o = fopen(argv[6], "wb");
            if (o) { fwrite(px, 1, (size_t)pw * ph * 4, o); fclose(o); }
        }
        paint(atoi(argv[4]), atoi(argv[5]));
        printf("painted again: %d instructions (kept)\n", insns);
        return 0;
    }
    printf("the PNG decoder on PNG files\n");
    run_cases();

    /* kept: a second paint only draws */
    picture("rgba.png");
    paint(400, 300);
    int decodes = stat(5);
    paint(400, 300);
    CHECK(stat(5) == decodes && draws == 1 && insns < 2000, "a second paint draws what was kept (no decoding)");
    CHECK(px_x == 10 + (400 - 90 * 4) / 2 && px_y == 20 + (300 - 60 * 4) / 2,
          "a small picture drawn 4 times larger, in the middle");
    paint(45, 30);
    CHECK(stat(5) == decodes + 1 && stat(10) == 2 && pw == 45, "a smaller window: decoded again at 1/2");
    paint(400, 300);
    CHECK(stat(5) == decodes + 1 && stat(10) == 1 && pw == 90, "the large window again: still kept whole (both kept)");

    /* the old blocks: image, image2, image3, cut in the middle of a byte */
    picture("rgba.png");
    nblk = 3; cut[0] = 1001; cut[1] = hexn / 2 + 1; cut[2] = hexn;
    paint(400, 300);
    CHECK(stat(0) == 1 && compare("rgba_s1.rgba") <= 1, "the text over the blocks image, image2, image3");

    /* damaged and missing */
    picture("noise.png"); hexn = hexn * 3 / 4; cut[0] = hexn;
    paint(100, 60);
    CHECK(stat(0) == -3 && !strcmp(said, "damaged PNG file"), "a file cut short: \"damaged PNG file\", no trap");
    free(hex); hex = 0; forget();
    paint(400, 300);
    CHECK(stat(0) == -1 && !strcmp(said, "no picture in this module"), "a module with no block image");

    /* png_paint_blend: runs (few colours) and lines (noise) */
    {
        static const char* files[] = { "pal.png", "rgba.png", "noise.png", "bootscreen" };
        static const int alphas[] = { 0, 28, 500, 972, 1000 };
        for (int f = 0; f < 4; f++) {
            if (f < 3) picture(files[f]);
            else {
                /* the boot screen's own picture: block image of bootscreen.nb */
                long n; char* m = (char*)load("../../modules/shell/bootscreen.nb", &n);
                if (!m) continue;
                m[n] = 0;
                char* s = strstr(m, "// data image\n");
                char* e = s ? strstr(s, "// end image") : NULL;
                if (!s || !e) { free(m); fails++; continue; }
                free(hex); hex = malloc((size_t)(e - s) + 1); hexn = 0;
                for (char* q = s + 14; q < e; q++)
                    if ((*q >= '0' && *q <= '9') || (*q >= 'a' && *q <= 'f')) hex[hexn++] = *q;
                free(m);
                nblk = 1; cut[0] = hexn;
                forget();
            }
            for (int i = 0; i < 5; i++) {
                int cmp = 0; char what[200];
                rects_calls = pixels_rows = 0;
                int worst = blend_check(alphas[i], 0x262626, &cmp);
                snprintf(what, sizeof what, "png_paint_blend %-9s alpha %4d: %d px, worst %d (%s, %d instr.)",
                         files[f], alphas[i], cmp, worst,
                         rects_calls ? "runs" : "lines", insns);
                CHECK(cmp > 0 && worst == 0 && (f < 3 || alphas[i] == 1000 || rects_calls == 1), what);
            }
        }
    }

    /* the memory */
    printf("    memory: %d pages at rest, %d after these decodes\n", rest, stat(13));
    CHECK(rest == 1, "one page at rest");
    printf("    most instructions in one paint: %d\n", max_insns);

    printf("%s\n", fails ? "SOME CHECKS FAILED" : "png files: all checks pass");
    return fails != 0;
}
