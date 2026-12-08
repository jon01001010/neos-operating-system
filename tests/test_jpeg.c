/* test_jpeg.c: the JPEG decoder (jpeg.nb) through the real parser and
 * interpreter. A photo module is played here: its block `image` is the
 * hex text of a test file in tests/jpeg/ (64 digits a line), served a
 * piece at a time by host_data_read_at. The drawn pixels are compared
 * with what libjpeg decoded (tests/jpeg/make_jpegs.py made both):
 * the mean difference per channel must be small (another inverse DCT
 * rounds a little differently, so not 0) and no value more than 4 off.
 * `jpegtest jpeg.nb DIR FILE.jpg W H [OUT.rgb]` only decodes FILE for a
 * W x H window and says how many instructions it took (and writes the
 * pixels drawn to OUT.rgb; EXIF_TURN=0 in the environment sets the
 * footer's exif_turn to 0). Also: photos turned the right way up by
 * their EXIF orientation (1-8, both byte orders, broken EXIF ignored),
 * the sizes 1/2, 1/4, 1/8 of a 1600 x 1200 photo, a progressive file
 * refused with its message, too big, no picture, kept between paints. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"
static nb_program* P;
static int fails;
#define CHECK(c, what) do { int ok_ = (c); printf("  %-62s %s\n", what, ok_ ? "OK" : "FAILED"); if (!ok_) fails++; } while (0)
#define ARGS(k) (void)u; *sp -= k; int32_t* a = st + *sp
#define RET(v) do { st[(*sp)++] = (v); return 0; } while (0)
static const char* dir;
static char* hex;           /* the block `image` of the photo module */
static long hexn;
static int maxpix = 307200;
static int turn = 1;         /* the footer's exif_turn */
static char said[256];
static uint8_t* px;          /* the last pixels drawn */
static int pw, ph, px_x, px_y, draws;

static void rds(uint32_t addr, char* out, int max) {
    size_t got = 0; nb_program_mem_read(P, addr, (uint8_t*)out, (size_t)max, &got);
    out[max - 1] = 0; out[strnlen(out, (size_t)max - 1)] = 0;
}
static int h_read_at(void* u, int32_t* st, int* sp) {
    ARGS(5); char mod[64], blk[24]; rds((uint32_t)a[0], mod, 64); rds((uint32_t)a[1], blk, 24);
    if (!hex || strcmp(blk, "image") || strcmp(mod, "photo")) RET(-1);
    long off = a[2], n = a[4];
    if (off >= hexn) RET(0);
    if (n > hexn - off) n = hexn - off;
    nb_program_mem_write(P, (uint32_t)a[3], (const uint8_t*)hex + off, (size_t)n);
    RET((int32_t)n);
}
static int h_get(void* u, int32_t* st, int* sp) {
    ARGS(3); char key[24]; rds((uint32_t)a[1], key, 24);
    if (!strcmp(key, "exif_turn")) RET(turn);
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
    FILE* f = fopen(path, "rb"); if (!f) { printf("  no %s\n", path); fails++; *n = 0; return 0; }
    fseek(f, 0, SEEK_END); *n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t* b = malloc((size_t)*n + 1); *n = (long)fread(b, 1, (size_t)*n, f); fclose(f); return b;
}
/* the photo module's block: the file as hex text, 64 digits a line */
static void photo(const char* jpg) {
    long n; uint8_t* b = load(jpg, &n);
    free(hex); hex = malloc((size_t)n * 2 + (size_t)n / 32 + 2); hexn = 0;
    for (long i = 0; i < n; i++) {
        hexn += sprintf(hex + hexn, "%02x", b[i]);
        if (i % 32 == 31 && i + 1 < n) hex[hexn++] = '\n';
    }
    free(b);
    {
        nb_interp_opts o = { 0 }; nb_interp_call(P, "jpeg_forget", 0, 0, &o);
    }
}
static int stat(int i) { nb_interp_opts o = { 0 }; int32_t v = i; return nb_interp_call(P, "jpeg_stat", &v, 1, &o).value; }
static int insns;
static int paint(int w, int h) {
    /* the kernel puts the caller's string in the top 16 KB */
    uint32_t at = (uint32_t)nb_program_mem_size(P) - 16384;
    nb_program_mem_write(P, at, (const uint8_t*)"photo", 6);
    int32_t args[5] = { (int32_t)at, 10, 20, w, h };
    nb_interp_opts o = { 0 }; o.instructions_max = 2000000000;
    said[0] = 0; draws = 0;
    nb_interp_result r = nb_interp_call(P, "jpeg_paint", args, 5, &o);
    if (r.trapped) { printf("  trap in jpeg_paint: %s\n", o.trap_msg); fails++; }
    insns = r.insn_count;
    return r.value;
}
/* mean and largest difference per channel between the pixels drawn (cut
 * to rw x rh, starting at x0, y0, each made `box` times smaller by
 * averaging) and an RGB reference */
static double compare(const char* refname, int rw, int rh, int x0, int y0, int box, int* worst) {
    long n; uint8_t* ref = load(refname, &n);
    if (!ref || n != (long)rw * rh * 3) { printf("  %s: %ld bytes, not %d\n", refname, n, rw * rh * 3); free(ref); return 999; }
    double sum[3] = { 0 }; *worst = 0;
    for (int y = 0; y < rh; y++)
        for (int x = 0; x < rw; x++)
            for (int c = 0; c < 3; c++) {
                int s = 0;
                for (int dy = 0; dy < box; dy++)
                    for (int dx = 0; dx < box; dx++) {
                        int sx = x0 + x * box + dx, sy = y0 + y * box + dy;
                        s += (sx < pw && sy < ph) ? px[((size_t)sy * pw + sx) * 4 + c] : 0;
                    }
                s = (s + box * box / 2) / (box * box);
                int d = abs(s - ref[((size_t)y * rw + x) * 3 + c]);
                sum[c] += d; if (d > *worst) *worst = d;
            }
    free(ref);
    double m = 0;
    for (int c = 0; c < 3; c++) { sum[c] /= (double)rw * rh; if (sum[c] > m) m = sum[c]; }
    return m;
}
/* the mean difference between the pixels drawn and an RGB reference
 * (rw x rh) made `box` times smaller by averaging. Only roughly the
 * same: made smaller, a 4:2:0 photo's colour samples are averaged over
 * twice the area, so on a small sharp picture the mean is several
 * values off (exactness is checked against the picture as stored) */
static double shrunk(const char* refname, int rw, int rh, int box) {
    long n; uint8_t* ref = load(refname, &n);
    if (!ref || n != (long)rw * rh * 3 || pw != rw / box || ph != rh / box) { free(ref); return 999; }
    double sum = 0;
    for (int y = 0; y < ph; y++)
        for (int x = 0; x < pw; x++)
            for (int c = 0; c < 3; c++) {
                int t = 0;
                for (int dy = 0; dy < box; dy++)
                    for (int dx = 0; dx < box; dx++) t += ref[((size_t)(y * box + dy) * rw + x * box + dx) * 3 + c];
                sum += abs((t + box * box / 2) / (box * box) - px[((size_t)y * pw + x) * 4 + c]);
            }
    free(ref);
    return sum / ((double)pw * ph * 3);
}
/* jpg drawn in a w x h window against ref (want_w x want_h), at scale
 * want_scale, with the EXIF orientation `exif` read (0 none) and turn
 * `used` applied */
static void turned(const char* jpg, const char* ref, int w, int h, int want_scale, int want_w, int want_h,
                   int exif, int used) {
    char what[160]; int worst = 0;
    photo(jpg);
    int got_h = paint(w, h);
    double m = want_scale == 1 ? compare(ref, want_w, want_h, 0, 0, 1, &worst) : shrunk(ref, want_w, want_h, want_scale);
    nb_interp_opts o = { 0 };
    int cw = nb_interp_call(P, "jpeg_content_w", 0, 0, &o).value;
    snprintf(what, sizeof what, "%-9s exif %d, turn %d: %dx%d 1/%d, mean %.2f, worst %d", jpg, stat(13), stat(14),
             pw, ph, stat(3), m, worst);
    CHECK(stat(0) == 1 && got_h == ph && pw * want_scale == want_w && ph * want_scale == want_h && cw == pw &&
          stat(3) == want_scale && stat(4) == pw && stat(5) == ph && stat(13) == exif && stat(14) == used &&
          m <= (want_scale == 1 ? 0.5 : 10.0) && (want_scale > 1 || worst <= 4), what);
}

static void one(const char* name, int w, int h, int want_scale, int want_w, int want_h, double tol) {
    char jpg[64], rgb[64], what[160]; int worst;
    snprintf(jpg, sizeof jpg, "%s.jpg", name); snprintf(rgb, sizeof rgb, "%s.rgb", name);
    photo(jpg);
    int got_h = paint(w, h);
    double m = compare(rgb, want_w, want_h, 0, 0, 1, &worst);
    snprintf(what, sizeof what, "%-8s %dx%d 1/%d: mean %.2f, worst %d, %d instructions",
             name, want_w, want_h, stat(3), m, worst, insns);
    CHECK(stat(0) == 1 && got_h == want_h && pw == want_w && ph == want_h && stat(3) == want_scale &&
          m <= tol && worst <= 4, what);
}

int main(int argc, char** argv) {
    if (argc < 3) { printf("usage: jpegtest jpeg.nb tests/jpeg\n"); return 2; }
    dir = argv[2];
    FILE* f = fopen(argv[1], "rb"); static char src[1 << 20]; size_t n = fread(src, 1, sizeof src - 1, f); src[n] = 0; fclose(f);
    nb_module* m = nb_parse(src, argv[1]); nb_bytecode* bc = nb_emit_bytecode(m, 1);
    nb_host_binding hb[] = {
        { "host_data_read_at", 5, 1, h_read_at, 0 }, { "host_cas10_get", 3, 1, h_get, 0 },
        { "host_time_ms", 0, 1, h_time, 0 }, { "host_draw_fill", 3, 0, h_fill, 0 },
        { "host_draw_str", 3, 0, h_str, 0 }, { "host_draw_pixels", 6, 0, h_pixels, 0 },
    };
    P = nb_program_link(bc, hb, 6);
    if (!P) { printf("link failed\n"); return 1; }
    const nb_meta* meta = nb_module_meta(m); if (meta && meta->memory > 0) nb_program_set_initial_pages(P, meta->memory);
    if (argc >= 6) {                 /* measure one file */
        const char* t = getenv("EXIF_TURN");
        if (t) turn = atoi(t);
        photo(argv[3]);
        int hh = paint(atoi(argv[4]), atoi(argv[5]));
        printf("%s: status %d, %dx%d at 1/%d -> %dx%d, EXIF orientation %d, turn %d, %d instructions, %d pages\n",
               argv[3], stat(0), stat(1), stat(2), stat(3), stat(4), hh, stat(13), stat(14), insns, stat(20));
        if (argc >= 7 && px) {
            FILE* o = fopen(argv[6], "wb");
            for (long i = 0; o && i < (long)pw * ph; i++) fwrite(px + i * 4, 1, 3, o);
            if (o) fclose(o);
        }
        return 0;
    }
    printf("the JPEG decoder\n");
    int rest = (int)(nb_program_mem_size(P) / 65536);

    /* small photos at their full size, against libjpeg */
    one("s420", 400, 300, 1, 64, 48, 0.5);
    CHECK(stat(8) == 3 && stat(9) == 2 && stat(10) == 2, "  4:2:0: three components, Y sampled 2 x 2 (EXIF, COM passed over)");
    one("s422", 400, 300, 1, 64, 48, 0.5);
    CHECK(stat(9) == 2 && stat(10) == 1, "  4:2:2: Y sampled 2 x 1");
    one("s444", 400, 300, 1, 64, 48, 0.5);
    one("s440", 400, 300, 1, 48, 40, 0.5);
    CHECK(stat(9) == 1 && stat(10) == 2, "  4:4:0: Y sampled 1 x 2");
    one("grey", 400, 300, 1, 64, 48, 0.5);
    CHECK(stat(8) == 1, "  grey: one component");
    one("q50", 400, 300, 1, 64, 48, 0.5);
    one("q95", 400, 300, 1, 64, 48, 0.5);
    one("odd37", 400, 300, 1, 37, 23, 0.5);
    one("odd61", 400, 300, 1, 61, 45, 0.5);
    one("restart", 400, 300, 1, 80, 56, 0.5);
    CHECK(stat(11) == 3, "  restart interval 3 MCUs");

    /* kept: a second paint only draws */
    photo("s420.jpg");
    paint(400, 300);
    int decodes = stat(7);
    paint(400, 300);
    CHECK(stat(7) == decodes && draws == 1 && insns < 1000, "a second paint draws what was kept (no decoding)");
    CHECK(px_x == 10 + (400 - 64) / 2 && px_y == 20 + (300 - 48) / 2, "drawn in the middle of the rectangle");
    paint(40, 30);
    CHECK(stat(7) == decodes + 1 && stat(3) == 2 && pw == 32 && ph == 24, "a smaller window: decoded again at 1/2");

    /* the large one at 1/8, 1/4, 1/2 */
    char what[160]; int worst; double mm;
    photo("big.jpg");
    paint(200, 150);
    mm = compare("big_s8.rgb", 200, 150, 0, 0, 1, &worst);
    snprintf(what, sizeof what, "big 1600x1200 at 1/8: 200x150, mean %.2f, worst %d, %d instructions", mm, worst, insns);
    CHECK(stat(0) == 1 && stat(3) == 8 && pw == 200 && ph == 150 && mm <= 3.0, what);
    printf("    memory: %d pages at rest, %d after this decode\n", rest, stat(20));
    paint(400, 300);
    mm = compare("big_s8.rgb", 200, 150, 0, 0, 2, &worst);
    snprintf(what, sizeof what, "big at 1/4: 400x300 (made 1/2 again), mean %.2f, worst %d, %d instr.", mm, worst, insns);
    CHECK(stat(0) == 1 && stat(3) == 4 && pw == 400 && ph == 300 && mm <= 3.0, what);
    paint(320, 240);
    CHECK(stat(3) == 8 && pw == 200, "a window smaller than 1/4: 1/8");
    maxpix = 500000;
    paint(800, 600);
    mm = compare("big_s2part.rgb", 128, 96, 320, 240, 1, &worst);
    snprintf(what, sizeof what, "big at 1/2: 800x600 (max_pixels 500000), a part: mean %.2f, worst %d", mm, worst);
    CHECK(stat(0) == 1 && stat(3) == 2 && pw == 800 && ph == 600 && mm <= 4.0, what);
    printf("    %d instructions; memory %d pages\n", insns, stat(20));
    maxpix = 4000000;
    paint(1600, 1200);
    CHECK(stat(3) == 2 && pw == 800, "1/1 would be 1600 wide (more than 1024): 1/2");
    maxpix = 100;
    {
        nb_interp_opts o = { 0 }; nb_interp_call(P, "jpeg_forget", 0, 0, &o);
    }
    paint(200, 150);
    CHECK(stat(0) == -6 && !strcmp(said, "too big"), "max_pixels 100: \"too big\"");
    maxpix = 307200;

    /* the right way up: one 40 x 24 picture with each EXIF orientation,
     * as PIL writes it (MM) and as written by hand in Intel order (II) */
    for (int n = 1; n <= 8; n++) {
        char jpg[32], ref[32];
        int w = n >= 5 ? 24 : 40, h = n >= 5 ? 40 : 24;
        snprintf(ref, sizeof ref, "o%d.rgb", n);
        snprintf(jpg, sizeof jpg, "o%d.jpg", n);
        turned(jpg, ref, 400, 300, 1, w, h, n, n);
        snprintf(jpg, sizeof jpg, "ii%d.jpg", n);
        turned(jpg, ref, 400, 300, 1, w, h, n, n);
    }
    turned("bad1.jpg", "o1.rgb", 400, 300, 1, 40, 24, 0, 1);
    printf("    (bad1: the list of tags past the segment's end)\n");
    turned("bad2.jpg", "o1.rgb", 400, 300, 1, 40, 24, 0, 1);
    printf("    (bad2: the orientation cut off by the segment's end)\n");
    /* the scale is chosen for the size shown: 24 x 40 fits 30 x 45 */
    turned("o6.jpg", "o6.rgb", 30, 45, 1, 24, 40, 6, 6);
    turned("o1.jpg", "o1.rgb", 30, 45, 2, 40, 24, 1, 1);
    {
        /* at 1/2, turned 90 counter-clockwise: exactly the picture as
         * stored, each pixel moved (x, y) -> (y, 19 - x) */
        uint8_t* one = malloc((size_t)pw * ph * 4); memcpy(one, px, (size_t)pw * ph * 4);
        int ow = pw, oh = ph, same = 1;
        turned("ii8.jpg", "o8.rgb", 20, 30, 2, 24, 40, 8, 8);
        for (int y = 0; y < oh; y++)
            for (int x = 0; x < ow; x++)
                if (pw != oh || memcmp(one + ((size_t)y * ow + x) * 4, px + ((size_t)(ow - 1 - x) * pw + y) * 4, 4)) same = 0;
        CHECK(same, "  at 1/2 the same pixels as stored, each in its turned place");
        free(one);
    }
    /* exif_turn 0: as stored; back to 1: the kept picture is turned */
    turn = 0;
    turned("o6.jpg", "o1.rgb", 400, 300, 1, 40, 24, 6, 1);
    turn = 1;
    int before = stat(7);
    paint(400, 300);
    CHECK(stat(7) == before + 1 && stat(14) == 6 && pw == 24 && ph == 40, "exif_turn back to 1: decoded again, turned");

    /* refused */
    photo("prog.jpg");
    int hh = paint(400, 300);
    CHECK(stat(0) == -4 && !strcmp(said, "progressive JPEG: not supported yet") && draws == 0 && hh > 0,
          "progressive: refused, said so");
    photo("s420.rgb");
    paint(400, 300);
    CHECK(stat(0) == -3 && !strcmp(said, "not a JPEG"), "not a JPEG");
    free(hex); hex = 0;
    { nb_interp_opts o = { 0 }; nb_interp_call(P, "jpeg_forget", 0, 0, &o); }
    paint(400, 300);
    CHECK(stat(0) == -1 && !strcmp(said, "no picture in this module"), "a module with no block image");
    /* damaged: the file cut short in the middle of the data */
    photo("s420.jpg"); hexn = hexn * 3 / 4;
    paint(400, 300);
    CHECK(stat(0) == 1 && pw == 64, "a file cut short: the part there is drawn, no trap");

    printf("%s\n", fails ? "SOME CHECKS FAILED" : "jpeg: all checks pass");
    return fails != 0;
}
