/* test_pane.c: pane.nb, the decoder of Pane pages, through the real parser
 * and interpreter. The page of modules/demo/pane_welcome.nb (and a few
 * small pages written here) are laid out at several widths; what pane
 * draws is recorded and checked: text where it should be, at the size
 * fnt asks for, never wider than its box, rows shared out, the window
 * never drawn outside.
 * usage: panetest modules/shell/pane.nb modules/demo/pane_welcome.nb */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"

static int fails;
#define CHECK(c, msg) do { if (c) printf("  %-62s OK\n", msg); \
    else { printf("  %-62s FAILED\n", msg); fails++; } } while (0)

static nb_program* P;
static const char* page;                /* what host_data_read gives */
static int scale = 1;

/* what was drawn */
typedef struct { int kind, x, y, w, h, scale, rgb; char text[256]; } op;
enum { OP_RECT = 1, OP_STR = 2 };
static op ops[20000];
static int nops, rgb;

static void rd(uint32_t addr, char* out, size_t max) {
    size_t got = 0;
    if (nb_program_mem_read(P, addr, (uint8_t*)out, max - 1, &got) != 0) got = 0;
    out[got] = 0; out[strnlen(out, got)] = 0;
}
static int h_data_read(void* u, int32_t* st, int* sp) {
    (void)u;
    int32_t max = st[*sp - 1], dst = st[*sp - 2];
    *sp -= 4;
    if (!page) { st[(*sp)++] = -1; return 0; }
    size_t n = strlen(page); if ((int32_t)n > max) n = max;
    nb_program_mem_write(P, dst, (const uint8_t*)page, n);
    st[(*sp)++] = (int32_t)n;
    return 0;
}
static int h_fill(void* u, int32_t* st, int* sp) { (void)u; rgb = st[*sp - 3] << 16 | st[*sp - 2] << 8 | st[*sp - 1]; *sp -= 3; return 0; }
static int h_rect(void* u, int32_t* st, int* sp) {
    (void)u;
    if (nops < 20000) ops[nops++] = (op){ OP_RECT, st[*sp - 4], st[*sp - 3], st[*sp - 2], st[*sp - 1], scale, rgb, "" };
    *sp -= 4; return 0;
}
static int h_str(void* u, int32_t* st, int* sp) {
    (void)u;
    if (nops < 20000) { op* o = &ops[nops++]; *o = (op){ OP_STR, st[*sp - 3], st[*sp - 2], 0, 0, scale, rgb, "" }; rd(st[*sp - 1], o->text, sizeof o->text); }
    *sp -= 3; return 0;
}
static int h_scale(void* u, int32_t* st, int* sp) { (void)u; scale = st[*sp - 1]; *sp -= 1; return 0; }

static int call(const char* fn, int32_t* a, int n) {
    nb_interp_opts o = { 0 }; o.instructions_max = 50000000;
    nb_interp_result r = nb_interp_call(P, fn, a, n, &o);
    if (r.trapped) { printf("  trap in %s: %s\n", fn, o.trap_msg); fails++; }
    return r.value;
}
/* lay out and draw `text` in a w x h window at (10, 20); its height */
static int paint(const char* text, int w, int h) {
    page = text; nops = 0; scale = 1;
    nb_program_mem_write(P, 200, (const uint8_t*)"pagemod", 8);
    int32_t a[5] = { 200, 10, 20, w, h };
    return call("pane_paint", a, 5);
}
static int stat(int what) { int32_t a[1] = { what }; return call("pane_stat", a, 1); }
static const op* find_str(const char* s) {
    for (int i = 0; i < nops; i++) if (ops[i].kind == OP_STR && strstr(ops[i].text, s)) return &ops[i];
    return 0;
}
static const op* exact(const char* s) {
    for (int i = 0; i < nops; i++) if (ops[i].kind == OP_STR && !strcmp(ops[i].text, s)) return &ops[i];
    return 0;
}
static int count_str(void) { int n = 0; for (int i = 0; i < nops; i++) n += ops[i].kind == OP_STR; return n; }
/* every string fits its window: x + len*8*scale <= 10 + w; and every rect is inside sideways */
static int inside(int w) {
    for (int i = 0; i < nops; i++) {
        const op* o = &ops[i];
        if (o->kind == OP_STR && (o->x < 10 || o->x + (int)strlen(o->text) * 8 * o->scale > 10 + w)) { printf("    out: \"%s\" at %d (scale %d)\n", o->text, o->x, o->scale); return 0; }
        if (o->kind == OP_RECT && (o->x < 10 || o->x + o->w > 10 + w)) { printf("    out: rect %d+%d\n", o->x, o->w); return 0; }
    }
    return 1;
}

/* the page block of a page module: its "//| " lines */
static char* page_of(const char* file) {
    FILE* f = fopen(file, "rb"); if (!f) { printf("no %s\n", file); exit(1); }
    static char s[1 << 20]; size_t n = fread(s, 1, sizeof s - 1, f); s[n] = 0; fclose(f);
    char* out = calloc(1, n + 1); char* o = out;
    const char* p = strstr(s, "\n// data page\n"); if (!p) { puts("no page block"); exit(1); }
    p = strchr(p + 1, '\n') + 1;
    while (*p && strncmp(p, "// end page", 11) != 0) {
        const char* e = strchr(p, '\n'); if (!e) break;
        if (!strncmp(p, "//| ", 4)) { memcpy(o, p + 4, e - p - 4); o += e - p - 4; }
        *o++ = '\n'; p = e + 1;
    }
    return out;
}

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    FILE* f = fopen(argv[1], "rb"); static char s[1 << 21]; size_t n = fread(s, 1, sizeof s - 1, f); s[n] = 0; fclose(f);
    nb_host_binding hb[] = {
        { "host_data_read", 4, 1, h_data_read, 0 }, { "host_draw_fill", 3, 0, h_fill, 0 },
        { "host_draw_rect", 4, 0, h_rect, 0 }, { "host_draw_str", 3, 0, h_str, 0 },
        { "host_draw_text_scale", 1, 0, h_scale, 0 },
    };
    nb_module* m = nb_parse(s, argv[1]);
    nb_bytecode* bc = nb_emit_bytecode(m, 1);
    P = nb_program_link(bc, hb, 5);
    if (!P) { puts("link failed"); return 1; }
    nb_program_set_initial_pages(P, nb_module_meta(m)->memory);
    const char* welcome = page_of(argv[2]);

    puts("pane: the welcome page");
    int h1 = paint(welcome, 560, 400);
    CHECK(h1 > 200, "it has a height, and it is returned");
    CHECK(stat(0) == h1, "pane_stat(0) is that height");
    CHECK(stat(1) == 0, "no line of it is passed over");
    const op* t = find_str("Pane on NEos");
    CHECK(t && t->scale == 2 && t->x == 10 + 16 + 2 && t->y == 20 + 16 + 2, "the title: fnt 28 is twice as large, inside pad 16");
    CHECK(t && t->rgb == (235 << 16 | 240 << 8 | 255), "in the fg written before it");
    if (!(ops[0].kind == OP_RECT && ops[0].x == 10 && ops[0].w == 560)) printf("    first: kind %d at %d+%d rgb %06x\n", ops[0].kind, ops[0].x, ops[0].w, ops[0].rgb);
    CHECK(ops[0].kind == OP_RECT && ops[0].x == 10 && ops[0].w == 560 && ops[0].rgb == (6 << 16 | 14 << 8 | 26), "the page's own background first, the window's width");
    CHECK(inside(560), "nothing is drawn outside the window sideways");
    const op* one = exact("one"), * two = find_str("two,"), * fixed = exact("a fixed 120");
    CHECK(one && two && fixed && one->y == two->y && two->y == fixed->y, "a row: its three boxes side by side");
    int inner = 560 - 32, share = (inner - 2 * 8 - 120) / 2;
    CHECK(one && two && one->x == 10 + 16 + 6 + 2 && two->x == one->x + share + 8, "the two without a size share what the fixed one leaves");
    CHECK(fixed && fixed->x == two->x + share + 8, "the fixed box comes after them");
    const op* btn = find_str("Save");
    CHECK(btn && strcmp(btn->text, "Save") == 0, "a button shows its label, not its id");
    const op* lnk = find_str("Pane in extra-ide");
    CHECK(lnk && strcmp(lnk->text, "Pane in extra-ide") == 0 && lnk->rgb == (80 << 16 | 176 << 8 | 255), "a link: its words (not its address), in the link colour");
    int underline = 0;
    for (int i = 0; i < nops; i++) if (lnk && ops[i].kind == OP_RECT && ops[i].x == lnk->x && ops[i].y == lnk->y + 15 && ops[i].w == 17 * 8 && ops[i].h == 1) underline = 1;
    CHECK(underline, "and underlined, as wide as its words");
    int lines560 = count_str();

    puts("pane: narrower");
    int h2 = paint(welcome, 240, 400);
    CHECK(h2 > h1, "the page is taller in a narrower window");
    CHECK(count_str() > lines560, "its text is broken into more lines");
    CHECK(inside(240), "and still nothing is drawn outside the window");
    int longword = 0;
    for (int i = 0; i < nops; i++) if (ops[i].kind == OP_STR && strstr(ops[i].text, "https://exam")) longword = (int)strlen(ops[i].text);
    CHECK(longword > 0 && longword * 8 <= 240 - 32 - 4, "a word longer than a line is broken inside");
    int h3 = paint(welcome, 1000, 400);
    CHECK(h3 < h1, "and shorter in a wider one");

    puts("pane: small pages");
    paint("txt aaaa bbbb cccc dddd\ntxt below", 10 * 8 + 4, 400);
    const op* a1 = find_str("aaaa bbbb"), * a2 = find_str("cccc dddd"), * below = find_str("below");
    CHECK(a1 && a2 && a2->y == a1->y + 16 && below && below->y == a2->y + 16 + 4, "ten characters to a line: two lines, and the next text below them");
    paint("col\n  bg 1 2 3\n  pad 5\n  txt in\nend\ntxt out", 200, 100);
    const op* in = find_str("in"), * out = find_str("out");
    CHECK(in && in->x == 10 + 5 + 2 && in->y == 20 + 5 + 2, "pad moves what is inside");
    CHECK(out && out->y == 20 + 5 + 20 + 5 + 2, "and the container is as tall as its content and padding");
    paint("row\n  box 50\n  end\n  box\n    txt rest\n  end\nend", 300, 100);
    const op* rest = find_str("rest");
    CHECK(rest && rest->x == 10 + 50 + 2, "box N in a row is N pixels wide");
    paint("col\n  box 40\n    txt a\n  end\n  txt b\nend", 300, 200);
    const op* b = find_str("b");
    CHECK(b && b->y == 20 + 40 + 2, "box N in a column is N pixels tall");
    paint("txt top\nscript\nend\ncol\nend script\ntxt after\ninp 1 hint\nset x 1\nwibble\ntbl\n  txt a | b\nend\ntxt last", 300, 200);
    CHECK(find_str("top") && find_str("after") && find_str("last") && find_str("a | b"), "a script block is skipped whole; a table's lines still show");
    CHECK(stat(1) == 3, "the lines not drawn are counted (inp, set, wibble)");
    paint("txt\nfg 1 2 3\ntxt x", 300, 100);
    CHECK(find_str("x") && find_str("x")->rgb == (1 << 16 | 2 << 8 | 3), "an empty txt is fine; fg applies to what follows");
    char big[20000]; big[0] = 0;
    for (int i = 0; i < 1200; i++) strcat(big, "txt x\n");
    paint(big, 300, 100);
    CHECK(stat(2) == 1024, "a page with too many parts stops at the limit, without a trap");
    page = 0; nops = 0;
    { nb_program_mem_write(P, 200, (const uint8_t*)"none", 5); int32_t a[5] = { 200, 10, 20, 300, 100 }; int r = call("pane_paint", a, 5);
      CHECK(r == 0 && find_str("no block called page"), "a module with no page block: a message, height 0"); }
    int32_t z[1] = { 0 };
    CHECK(call("pane_content_w", z, 0) == 0, "pane_content_w: 0, pages wrap");

    printf("%s\n", fails ? "pane: FAILED" : "pane: all checks passed");
    return fails ? 1 : 0;
}
