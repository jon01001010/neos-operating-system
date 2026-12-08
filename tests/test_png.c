/* test_png.c — the PNG decoder (png.nb, which has its own streaming
 * DEFLATE decoder) and the codec modules (bitstream, huffman, deflate,
 * zlib) that reach each other only through the kernel. This loads them
 * and the picture modules the way the system does —
 * separate memories, calls between modules by function name, `buf` and
 * `out` arguments copied into the callee and back (as the loader's
 * buffer bridge does), data blocks, the real host_draw service drawing
 * into a frame buffer — and checks that
 *   - the four codec test modules give their passing results,
 *   - every test picture decodes to exactly the pixels its `expect`
 *     block lists (modules/tests/pic_*.nb, made by make_testpics.py),
 *     and the pictures that must be refused are, with the right status,
 *   - the two demo pictures decode to the right pixels (checksum),
 *   - png_paint puts them on the screen at the right place and scale,
 *     inside the clip (made half as large in a rectangle smaller than
 *     the picture), and a picture that is kept is not decoded again,
 *   - no call needs more instructions than the kernel allows.
 *
 * Usage: pngtest FILE.nb ...   (codecs, tests and pictures, any order)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"
#include "kernel.h"
#include "host_draw.h"

#define BUDGET   50000000        /* NB_CALL_INSN_BUDGET in nb/nb_runtime.c */
#define MAX_MODS 48
#define MAX_BLK  6
#define FB_W 240
#define FB_H 160

typedef struct { char name[24]; char* text; int len; } blk_t;
typedef struct {
    char        name[32];
    char        format[16];
    char*       src;
    nb_bytecode* bc;
    nb_program*  prog;
    long long   insns;            /* instructions it has executed */
    long        calls;            /* calls made into it */
    blk_t       blk[MAX_BLK];
    int         n_blk;
} mod_t;

static mod_t   g_mods[MAX_MODS];
static int     g_n;
static mod_t*  g_cur;             /* whose memory host calls read and write */
static kernel_t* g_k;
static uint8_t g_fb[FB_W * FB_H * 4];
static int     g_max_insn;        /* most instructions any one call used */
static char    g_max_what[80];
static int     g_fail;
static int     check_quiet;   /* report failures only */

static void fail(const char* fmt, const char* a, long b, long c) {
    printf("  FAIL: "); printf(fmt, a, b, c); printf("\n");
    g_fail++;
}

static char* slurp(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    char* s = malloc((size_t)n + 1);
    if (s && fread(s, 1, (size_t)n, f) != (size_t)n) { free(s); s = NULL; }
    if (s) s[n] = 0;
    fclose(f);
    return s;
}

static mod_t* find_mod(const char* name) {
    for (int i = 0; i < g_n; i++) if (!strcmp(g_mods[i].name, name)) return &g_mods[i];
    return NULL;
}
static blk_t* find_blk(mod_t* m, const char* name, int create) {
    for (int i = 0; m && i < m->n_blk; i++) if (!strcmp(m->blk[i].name, name)) return &m->blk[i];
    if (!m || !create || m->n_blk >= MAX_BLK) return NULL;
    blk_t* b = &m->blk[m->n_blk++];
    snprintf(b->name, sizeof(b->name), "%s", name);
    b->text = NULL; b->len = 0;
    return b;
}

/* "// data NAME" ... "//| line" ... as shell_host.c reads them */
static void load_blocks(mod_t* m) {
    const char* p = m->src;
    while ((p = strstr(p, "// data ")) != NULL) {
        if (p != m->src && p[-1] != '\n') { p += 8; continue; }
        const char* nm = p + 8;
        const char* eol = strchr(nm, '\n');
        if (!eol) break;
        char name[24];
        size_t nl = (size_t)(eol - nm);
        if (nl == 0 || nl >= sizeof(name)) { p = nm; continue; }
        memcpy(name, nm, nl); name[nl] = 0;
        char* buf = malloc(strlen(eol) + 1);
        int n = 0;
        const char* q = eol + 1;
        while (!strncmp(q, "//|", 3)) {
            const char* l = q + 3;
            if (*l == ' ') l++;
            const char* e = strchr(l, '\n');
            size_t ll = e ? (size_t)(e - l) : strlen(l);
            memcpy(buf + n, l, ll); n += (int)ll;
            buf[n++] = '\n';
            if (!e) break;
            q = e + 1;
        }
        if (n > 0) n--;
        blk_t* b = find_blk(m, name, 1);
        if (b) { b->text = buf; b->len = n; } else free(buf);
        p = q;
    }
}

/* a number from the Cas10 footer, or dflt */
static int footer_num(mod_t* m, const char* key, int dflt) {
    const char* p = m ? strstr(m->src, "\n// cas10: 1") : NULL;
    char pat[48];
    snprintf(pat, sizeof(pat), "\n// %s: ", key);
    p = p ? strstr(p, pat) : NULL;
    return p ? atoi(p + strlen(pat)) : dflt;
}

/* ─── What a module can call ─────────────────────────────────────── */

typedef struct { const char* name; int np; int ret; uint32_t buf_mask, out_mask; } ext_t;

static int32_t call_mod(mod_t* m, const char* fn, const int32_t* args, int n, int* trapped) {
    nb_interp_opts o;
    memset(&o, 0, sizeof(o));
    o.instructions_max = BUDGET;
    mod_t* prev = g_cur;
    g_cur = m;
    nb_interp_result r = nb_interp_call(m->prog, fn, args, n, &o);
    g_cur = prev;
    m->insns += r.insn_count;
    m->calls++;
    if (r.insn_count > g_max_insn) {
        g_max_insn = r.insn_count;
        snprintf(g_max_what, sizeof(g_max_what), "%s.%s", m->name, fn);
    }
    if (r.trapped) {
        printf("  TRAP in %s.%s: %s\n", m->name, fn, o.trap_msg);
        g_fail++;
    }
    if (trapped) *trapped = r.trapped;
    return r.value;
}

static void mem_str(uint32_t addr, char* out, size_t max) {
    size_t got = 0;
    out[0] = 0;
    if (nb_program_mem_read(g_cur->prog, addr, (uint8_t*)out, max - 1, &got) == 0) out[got] = 0;
    out[max - 1] = 0;
}

static int draw_mem_read(void* user, uint32_t addr, uint8_t* buf, size_t max, size_t* out) {
    (void)user;
    return g_cur ? nb_program_mem_read(g_cur->prog, addr, buf, max, out) : -1;
}

static int tramp(void* user, int32_t* stk, int* sp) {
    ext_t* e = (ext_t*)user;
    int32_t a[8] = {0};
    int32_t rv = 0;
    for (int i = 0; i < e->np; i++) a[i] = stk[*sp - e->np + i];
    *sp -= e->np;
    char s1[64], s2[64];

    if (!strcmp(e->name, "host_data_read")) {
        mem_str((uint32_t)a[0], s1, sizeof(s1)); mem_str((uint32_t)a[1], s2, 24);
        blk_t* b = find_blk(find_mod(s1), s2, 0);
        rv = -1;
        if (b) {
            rv = b->len < a[3] ? b->len : a[3];
            if (rv > 0) nb_program_mem_write(g_cur->prog, (uint32_t)a[2], (const uint8_t*)b->text, (size_t)rv);
        }
    } else if (!strcmp(e->name, "host_data_read_at")) {
        /* a piece of a block's text, from byte a[2] */
        mem_str((uint32_t)a[0], s1, sizeof(s1)); mem_str((uint32_t)a[1], s2, 24);
        blk_t* b = find_blk(find_mod(s1), s2, 0);
        rv = -1;
        if (b && a[2] >= 0 && a[4] >= 0) {
            rv = a[2] >= b->len ? 0 : (b->len - a[2] < a[4] ? b->len - a[2] : a[4]);
            if (rv > 0) nb_program_mem_write(g_cur->prog, (uint32_t)a[3], (const uint8_t*)b->text + a[2], (size_t)rv);
        }
    } else if (!strcmp(e->name, "host_data_write")) {
        mem_str((uint32_t)a[0], s1, sizeof(s1)); mem_str((uint32_t)a[1], s2, 24);
        blk_t* b = find_blk(find_mod(s1), s2, 1);
        rv = -1;
        if (b && a[3] >= 0 && a[3] <= 32768) {
            char* t = malloc((size_t)a[3] + 1);
            size_t got = 0;
            if (a[3]) nb_program_mem_read(g_cur->prog, (uint32_t)a[2], (uint8_t*)t, (size_t)a[3], &got);
            if ((int)got == a[3]) { free(b->text); b->text = t; b->len = a[3]; rv = a[3]; }
            else free(t);
        }
    } else if (!strcmp(e->name, "host_mem_copy")) {
        uint8_t* t = a[2] > 0 ? malloc((size_t)a[2]) : NULL;
        size_t got = 0;
        rv = -1;
        if (t && nb_program_mem_read(g_cur->prog, (uint32_t)a[1], t, (size_t)a[2], &got) == 0
            && (int)got == a[2]
            && nb_program_mem_write(g_cur->prog, (uint32_t)a[0], t, (size_t)a[2]) == 0) rv = a[2];
        free(t);
    } else if (!strcmp(e->name, "host_cas10_get")) {
        mem_str((uint32_t)a[0], s1, sizeof(s1)); mem_str((uint32_t)a[1], s2, 24);
        rv = footer_num(find_mod(s1), s2, a[2]);
    } else if (!strcmp(e->name, "host_time_ms")) {
        rv = 0;
    } else if (!strncmp(e->name, "host_draw_", 10)) {
        wasm_val v[8], out;
        for (int i = 0; i < e->np; i++) { v[i].t = WT_I32; v[i].v.i32 = a[i]; }
        out.v.i32 = 0;
        if (kernel_call(g_k, "host_draw", e->name, v, e->np, e->ret ? &out : NULL) != K_OK) {
            printf("  host_draw has no %s\n", e->name);
            return -1;
        }
        rv = out.v.i32;
    } else {
        /* a function of another module, found by name */
        mod_t* m = NULL;
        for (int i = 0; i < g_n && !m; i++)
            if (g_mods[i].bc && nb_bytecode_find(g_mods[i].bc, e->name)) m = &g_mods[i];
        int trapped = 0;
        if (!m) { printf("  no module provides %s\n", e->name); return -1; }
        /* `buf` and `out` arguments: room at the top 16 KB of the
         * callee's memory, as the loader's bridge region */
        uint32_t from[8], dest[8], len[8];
        int nb = 0;
        if ((e->buf_mask | e->out_mask) && m != g_cur) {
            if (nb_program_mem_size(m->prog) == 0) {
                uint8_t z = 0;
                nb_program_mem_write(m->prog, 0, &z, 1);
            }
            uint32_t at = (uint32_t)nb_program_mem_size(m->prog) - 16384;
            for (int i = 0; i + 1 < e->np && nb < 8; i++) {
                if (!(((e->buf_mask | e->out_mask) >> i) & 1) || a[i + 1] <= 0) continue;
                uint32_t n = a[i + 1] > 4096 ? 4096 : (uint32_t)a[i + 1];
                if ((e->buf_mask >> i) & 1) {
                    uint8_t* t = malloc(n);
                    size_t got = 0;
                    nb_program_mem_read(g_cur->prog, (uint32_t)a[i], t, n, &got);
                    nb_program_mem_write(m->prog, at, t, got);
                    free(t);
                    len[nb] = 0;
                } else len[nb] = n;
                from[nb] = (uint32_t)a[i];
                dest[nb] = at;
                a[i] = (int32_t)at;
                at += n;
                nb++;
            }
        }
        mod_t* caller = g_cur;
        rv = call_mod(m, e->name, a, e->np, &trapped);
        if (trapped) return -1;
        for (int b = 0; b < nb; b++) {
            if (!len[b]) continue;
            uint8_t* t = malloc(len[b]);
            size_t got = 0;
            nb_program_mem_read(m->prog, dest[b], t, len[b], &got);
            nb_program_mem_write(caller->prog, from[b], t, got);
            free(t);
        }
    }
    if (e->ret) stk[(*sp)++] = rv;
    return 0;
}

static int load(const char* path) {
    if (g_n >= MAX_MODS) return -1;
    mod_t* m = &g_mods[g_n];
    memset(m, 0, sizeof(*m));
    m->src = slurp(path);
    if (!m->src) { printf("%s: cannot read\n", path); return -1; }
    nb_module* ast = nb_parse(m->src, path);
    if (!ast || nb_module_error_count(ast)) {
        printf("%s: parse error", path);
        if (ast && nb_module_error_count(ast))
            printf(" line %d: %s", nb_module_error(ast, 0)->line, nb_module_error(ast, 0)->message);
        printf("\n");
        return -1;
    }
    const nb_meta* meta = nb_module_meta(ast);
    snprintf(m->name, sizeof(m->name), "%s", meta && meta->name ? meta->name : "?");
    snprintf(m->format, sizeof(m->format), "%s", meta && meta->format ? meta->format : "nb");
    m->bc = nb_emit_bytecode(ast, 1);
    if (!m->bc) { printf("%s: does not compile\n", path); return -1; }
    int nx = nb_module_extern_count(ast);
    nb_host_binding* hb = calloc((size_t)nx + 1, sizeof(*hb));
    for (int i = 0; i < nx; i++) {
        const nb_extern* x = nb_module_extern(ast, i);
        ext_t* e = malloc(sizeof(*e));
        e->name = strdup(x->name);
        e->np = x->n_params;
        e->ret = x->ret != NB_T_NONE;
        e->buf_mask = x->buf_mask;
        e->out_mask = x->out_mask;
        hb[i].name = e->name; hb[i].n_params = e->np; hb[i].returns = e->ret;
        hb[i].fn = tramp; hb[i].user = e;
    }
    m->prog = nb_program_link(m->bc, hb, nx);
    if (!m->prog) { printf("%s: does not link (an extern is missing)\n", path); return -1; }
    nb_program_set_initial_pages(m->prog, meta && meta->memory > 0 ? meta->memory : 1);
    load_blocks(m);
    g_n++;
    return 0;
}

/* ─── Calls into the png module ──────────────────────────────────── */

static mod_t* g_png;

/* call a png function whose first argument is a module name: the name is
 * copied into the top of the module's memory, as the kernel's string
 * bridge does */
static int32_t png_named(const char* fn, const char* name, const int32_t* more, int n_more) {
    uint32_t at = (uint32_t)nb_program_mem_size(g_png->prog);
    if (at == 0) {                 /* memory appears with the first call */
        int32_t z = 0;
        call_mod(g_png, "png_stat", &z, 1, NULL);
        at = (uint32_t)nb_program_mem_size(g_png->prog);
    }
    at -= 4096;
    nb_program_mem_write(g_png->prog, at, (const uint8_t*)name, strlen(name) + 1);
    int32_t a[8];
    a[0] = (int32_t)at;
    for (int i = 0; i < n_more; i++) a[1 + i] = more[i];
    return call_mod(g_png, fn, a, 1 + n_more, NULL);
}
static int32_t png_stat(int i) {
    int32_t a = i;
    return call_mod(g_png, "png_stat", &a, 1, NULL);
}
static uint32_t png_pixel(int x, int y) {
    int32_t a[2] = { x, y };
    return (uint32_t)call_mod(g_png, "png_pixel", a, 2, NULL);
}

static int hexv(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static void check_picture(mod_t* m) {
    int want = footer_num(m, "expect_status", 1);
    int st = png_named("png_open", m->name, NULL, 0);
    blk_t* ex = find_blk(m, "expect", 0);
    if (st != want) { fail("%s: status %ld, expected %ld", m->name, st, want); return; }
    if (st != 1 || !ex) {
        printf("  %-12s status %d as expected\n", m->name, st);
        return;
    }
    int w = png_stat(1), h = png_stat(2), bad = 0, n = 0;
    const char* p = ex->text;
    for (int i = 0; i < w * h && !bad; i++) {
        uint32_t v = 0;
        for (int d = 0; d < 8; ) {
            if (!*p) { bad = 1; break; }
            int hv = hexv(*p++);
            if (hv >= 0) { v = (v << 4) | (uint32_t)hv; d++; }
        }
        if (bad) break;
        if (png_pixel(i % w, i / w) != v) {
            printf("  FAIL: %s: pixel (%d,%d) is %08x, expected %08x\n",
                   m->name, i % w, i / w, png_pixel(i % w, i / w), v);
            g_fail++;
            return;
        }
        n++;
    }
    while (*p && hexv(*p) < 0) p++;
    if (bad || *p) { fail("%s: expect block does not hold %ld x %ld pixels", m->name, w, h); return; }
    if (!check_quiet)
        printf("  %-12s %dx%d type %d, %d bits: %d pixels match\n",
               m->name, w, h, png_stat(3), png_stat(4), n);
}

/* checksum of the decoded picture's pixels, as make_testpics.py prints */
static uint32_t pixels_fnv(void) {
    uint32_t hv = 2166136261u;
    int w = png_stat(1), h = png_stat(2);
    for (int i = 0; i < w * h; i++) {
        uint32_t v = png_pixel(i % w, i / w);
        for (int s = 24; s >= 0; s -= 8) hv = (hv ^ ((v >> s) & 255)) * 16777619u;
    }
    return hv;
}

static void check_demo(const char* name, int w, int h, uint32_t sum) {
    if (!find_mod(name)) { fail("%s: not given", name, 0, 0); return; }
    int st = png_named("png_open", name, NULL, 0);
    if (st != 1) { fail("%s: status %ld", name, st, 0); return; }
    if (png_stat(1) != w || png_stat(2) != h) { fail("%s: is %ld x %ld", name, png_stat(1), png_stat(2)); return; }
    uint32_t got = pixels_fnv();
    if (got != sum) { fail("%s: pixel checksum %ld, expected %ld", name, (long)got, (long)sum); return; }
    if (!check_quiet) printf("  %-12s %dx%d: pixels match (checksum %u)\n", name, w, h, got);
}

static uint32_t fb_at(int x, int y) {
    const uint8_t* p = g_fb + (y * FB_W + x) * 4;
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | 255u;
}

static void draw(const char* fn, int a, int b, int c, int d) {
    wasm_val v[4];
    int n = !strcmp(fn, "host_draw_clear") ? 3 : 4;
    v[0].t = v[1].t = v[2].t = v[3].t = WT_I32;
    v[0].v.i32 = a; v[1].v.i32 = b; v[2].v.i32 = c; v[3].v.i32 = d;
    kernel_call(g_k, "host_draw", fn, v, n, NULL);
}

/* paint `name` into the rectangle with the clip given, and check every
 * screen pixel: the picture where it belongs (opaque pictures only),
 * the background everywhere else */
static void check_paint(const char* name, int x, int y, int w, int h,
                        int clx, int cly, int clw, int clh, int scale) {
    const uint32_t bg = 0x102030ffu;
    draw("host_draw_clip", 0, 0, 0, 0);
    draw("host_draw_clear", 0x10, 0x20, 0x30, 0);
    draw("host_draw_clip", clx, cly, clw, clh);
    int32_t r[4] = { x, y, w, h };
    png_named("png_paint", name, r, 4);
    draw("host_draw_clip", 0, 0, 0, 0);
    int pw = png_stat(11), ph = png_stat(12);      /* the size kept */
    int px = x + (w > pw * scale ? (w - pw * scale) / 2 : 0);
    int py = y + (h > ph * scale ? (h - ph * scale) / 2 : 0);
    int bad = 0;
    for (int yy = 0; yy < FB_H && !bad; yy++)
        for (int xx = 0; xx < FB_W && !bad; xx++) {
            int in_pic = xx >= px && yy >= py && xx < px + pw * scale && yy < py + ph * scale;
            int in_clip = xx >= clx && yy >= cly && xx < clx + clw && yy < cly + clh;
            uint32_t want = in_pic && in_clip ? png_pixel((xx - px) / scale, (yy - py) / scale) : bg;
            if (fb_at(xx, yy) != want) {
                printf("  FAIL: %s painted at scale %d: screen (%d,%d) is %08x, expected %08x\n",
                       name, scale, xx, yy, fb_at(xx, yy), want);
                bad = 1;
            }
        }
    if (bad) g_fail++;
    else printf("  %-12s painted at scale %d, clip %dx%d: screen matches\n", name, scale, clw, clh);
}

static void run_test(const char* mod, const char* fn, int want) {
    mod_t* m = find_mod(mod);
    if (!m) { fail("%s: not given", mod, 0, 0); return; }
    int got = call_mod(m, fn, NULL, 0, NULL);
    if (got != want) fail("%s gives %ld, expected %ld", fn, got, want);
    else printf("  %-12s %s = %d\n", mod, fn, got);
}

int main(int argc, char** argv) {
    for (int i = 1; i < argc; i++)
        if (load(argv[i]) != 0) return 1;
    g_png = find_mod("png");
    if (!g_png) { printf("the png module was not given\n"); return 1; }

    g_k = kernel_create();
    host_draw_config dc;
    memset(&dc, 0, sizeof(dc));
    dc.backend = HOST_DRAW_BACKEND_FRAMEBUFFER;
    dc.width = FB_W; dc.height = FB_H; dc.pixels = g_fb;
    dc.mem_read = draw_mem_read;
    if (!g_k || host_draw_register(g_k, "host_draw", &dc) != K_OK) {
        printf("cannot start host_draw\n");
        return 1;
    }

    printf("codec modules:\n");
    run_test("bitstream_test", "bits_run_test", 42118);
    run_test("huffman_test", "hf_run_test", 1023);
    run_test("deflate_test", "df_run_test", 1111);
    run_test("zlib_test", "zlib_run_test", 1);

    printf("pictures:\n");
    int n_pic = 0;
    for (int i = 0; i < g_n; i++)
        if (!strcmp(g_mods[i].format, "png") && strncmp(g_mods[i].name, "pic_", 4) == 0) {
            check_picture(&g_mods[i]);
            n_pic++;
        }
    /* the checksums make_testpics.py prints */
    check_demo("testpic", 64, 48, 843048540u);
    check_demo("tinypic", 32, 32, 473997668u);
    /* a picture over three data blocks (image, image2, image3) */
    check_demo("angel", 256, 150, 247752549u);

    printf("painting:\n");
    call_mod(g_png, "png_forget", NULL, 0, NULL);
    int before = png_stat(5);
    /* 64x48 in 100x80: scale 1, centred. 32x32 in 100x80: scale 2. (Real
     * PNG files, large ones made smaller: tests/test_pngfile.c.) */
    check_paint("testpic", 20, 10, 100, 80, 20, 10, 100, 80, 1);
    check_paint("tinypic", 20, 10, 100, 80, 20, 10, 100, 80, 2);
    check_paint("tinypic", 20, 10, 100, 80, 20, 10, 100, 80, 2);
    check_paint("testpic", 20, 10, 200, 150, 20, 10, 200, 150, 3);
    /* a clip smaller than the picture, and a rectangle smaller than it */
    check_paint("testpic", 20, 10, 200, 150, 60, 40, 50, 30, 3);
    /* a rectangle smaller than the picture: made half as large (decoded
     * again at 1/2), then a large rectangle again (still kept whole) */
    check_paint("testpic", 30, 20, 40, 30, 30, 20, 40, 30, 1);
    if (png_stat(10) != 2 || png_stat(11) != 32 || png_stat(12) != 24)
        fail("%s: in 40x30 kept at 1/%ld, %ld wide; expected 1/2, 32", "testpic", png_stat(10), png_stat(11));
    check_paint("testpic", 20, 10, 100, 80, 20, 10, 100, 80, 1);
    int decodes = png_stat(5) - before;
    if (decodes != 3) fail("%s: %ld decodes for seven paints of two pictures; expected 3", "kept pictures", decodes, 0);
    else printf("  seven paints of two pictures (one at half size) decoded %d times\n", decodes);

    /* more pictures than are kept, each asked for again and again: the
     * pixels must stay right while pictures are dropped and decoded anew */
    for (int round = 0; round < 3; round++)
        for (int i = 0; i < g_n; i++)
            if (!strcmp(g_mods[i].format, "png") && find_blk(&g_mods[i], "expect", 0)) {
                check_quiet = 1;
                check_picture(&g_mods[i]);
                check_demo(round & 1 ? "tinypic" : "testpic", round & 1 ? 32 : 64,
                           round & 1 ? 32 : 48, round & 1 ? 473997668u : 843048540u);
                check_quiet = 0;
            }
    printf("  every picture asked for three more times, in turn: %s\n", g_fail ? "FAILED" : "pixels match");

    printf("work done, in instructions (and calls received):");
    for (int i = 0; i < g_n; i++)
        if (strcmp(g_mods[i].format, "png") && !strstr(g_mods[i].name, "_test"))
            printf(" %s %lld (%ld)", g_mods[i].name, g_mods[i].insns, g_mods[i].calls);
    printf("\n");
    printf("most instructions in one call: %d (%s), limit %d\n", g_max_insn, g_max_what, BUDGET);
    if (g_max_insn > BUDGET / 2) fail("%s uses more than half the budget", g_max_what, 0, 0);
    printf("png: %d test pictures and 3 demo pictures checked, %d failed\n", n_pic, g_fail);
    return g_fail ? 1 : 0;
}
