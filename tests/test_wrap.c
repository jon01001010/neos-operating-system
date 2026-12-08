/* test_wrap.c: every file becomes a module. The file table (filetypes.nb)
 * and the wrapper (wrap.nb) through the real parser and interpreter, the
 * card played here. Checked: a text file becomes a document module (its
 * lines readable, CR LF cleaned), a JPEG and a PNG picture modules whose
 * hex is the file byte for byte, every module made parses as NB with its
 * header right; names taken get the date (doc.nb's doc_free_name); a name starting with a digit;
 * a type not in the table; a file too big; the DROP folder at start.
 *   usage: wraptest modules/shell/filetypes.nb modules/shell/wrap.nb modules/shell/doc.nb */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"
static int fails;
#define CHECK(c, what) do { int ok_ = (c); printf("  %-62s %s\n", what, ok_ ? "OK" : "FAILED"); if (!ok_) fails++; } while (0)
#define ARGS(k) *sp -= k; int32_t* a = st + *sp
#define RET(v) do { st[(*sp)++] = (v); return 0; } while (0)

typedef struct { char dir[16], name[16]; unsigned char* data; int n; int gone; } cfile;
static cfile files[64]; static int nfiles;
static nb_program *FT, *WR, *P;
static char* ftsrc;
static char opened[64]; static int rescans;
static const char* taken[] = { "notes", "desktop", 0 };

static cfile* find(const char* d, const char* n) {
    for (int i = 0; i < nfiles; i++) if (!files[i].gone && !strcmp(files[i].dir, d) && !strcasecmp(files[i].name, n)) return &files[i];
    return NULL;
}
static cfile* add(const char* d, const char* n, const void* data, int len) {
    cfile* f = &files[nfiles++]; snprintf(f->dir, 16, "%s", d); snprintf(f->name, 16, "%s", n);
    f->data = malloc((size_t)len + 1); memcpy(f->data, data, (size_t)len); f->n = len; f->data[len] = 0; return f;
}
static void rds(nb_program* p, uint32_t a, char* out, int max) { size_t got = 0; nb_program_mem_read(p, a, (uint8_t*)out, (size_t)max, &got); out[max - 1] = 0; }
static void wr(nb_program* p, uint32_t a, const void* s, size_t n) { nb_program_mem_write(p, a, (const uint8_t*)s, n); }
static int32_t call(nb_program* p, const char* fn, int32_t* args, int n) {
    nb_program* prev = P; P = p;
    nb_interp_opts o = { 0 }; o.instructions_max = 2000000000;
    nb_interp_result r = nb_interp_call(p, fn, args, n, &o);
    if (r.trapped) { printf("  trap in %s: %s\n", fn, o.trap_msg); fails++; }
    P = prev;
    return r.value;
}
/* the shell */
static int h_list(void* u, int32_t* st, int* sp) {
    (void)u; ARGS(4); char d[16]; rds(P, (uint32_t)a[0], d, 16); int k = 0;
    for (int i = 0; i < nfiles; i++) if (!files[i].gone && !strcmp(files[i].dir, d)) {
        if (k++ == a[1]) { char l[64]; snprintf(l, sizeof l, "f %s %d", files[i].name, files[i].n);
            wr(P, (uint32_t)a[2], l, strlen(l) + 1); RET((int)strlen(l)); }
    }
    RET(-1);
}
static int h_read(void* u, int32_t* st, int* sp) {
    (void)u; ARGS(5); char d[16], n[16]; rds(P, (uint32_t)a[0], d, 16); rds(P, (uint32_t)a[1], n, 16);
    cfile* f = find(d, n); if (!f) RET(-1);
    int k = f->n - a[2]; if (k < 0) k = 0; if (k > a[4]) k = a[4]; if (k > 4096) k = 4096;
    wr(P, (uint32_t)a[3], f->data + a[2], (size_t)k); RET(k);
}
static int h_append(void* u, int32_t* st, int* sp) {
    (void)u; ARGS(4); char d[16], n[16]; rds(P, (uint32_t)a[0], d, 16); rds(P, (uint32_t)a[1], n, 16);
    cfile* f = find(d, n); if (!f) f = add(d, n, "", 0);
    f->data = realloc(f->data, (size_t)(f->n + a[3] + 1)); size_t got = 0;
    nb_program_mem_read(P, (uint32_t)a[2], f->data + f->n, (size_t)a[3], &got); f->n += a[3]; f->data[f->n] = 0; RET(a[3]);
}
static int h_delete(void* u, int32_t* st, int* sp) {
    (void)u; ARGS(2); char d[16], n[16]; rds(P, (uint32_t)a[0], d, 16); rds(P, (uint32_t)a[1], n, 16);
    cfile* f = find(d, n); if (!f) RET(-1); f->gone = 1; RET(0);
}
static int h_rescan(void* u, int32_t* st, int* sp) { (void)u; ARGS(0); (void)a; rescans++; RET(1); }
static int h_kindex(void* u, int32_t* st, int* sp) {
    (void)u; ARGS(1); char n[64]; rds(P, (uint32_t)a[0], n, 64);
    for (int i = 0; taken[i]; i++) if (!strcmp(n, taken[i])) RET(i);
    for (int i = 0; i < nfiles; i++) if (!strcmp(files[i].dir, "MODULES")) {
        char want[80]; snprintf(want, sizeof want, "// name: %s\n", n);
        if (strstr((char*)files[i].data, want)) RET(10 + i);
    }
    RET(-1);
}
static int max_bytes = 8388608;
static int h_cget(void* u, int32_t* st, int* sp) {
    (void)u; ARGS(3); char k[32]; rds(P, (uint32_t)a[1], k, 32); RET(!strcmp(k, "max_bytes") ? max_bytes : a[2]);
}
/* filetypes' own footer, read from its file */
static int h_cstr(void* u, int32_t* st, int* sp) {
    (void)u; ARGS(4); char m[64], k[32]; rds(P, (uint32_t)a[0], m, 64); rds(P, (uint32_t)a[1], k, 32);
    if (strcmp(m, "filetypes")) RET(-1);
    char pat[48]; snprintf(pat, sizeof pat, "\n// %s:", k);
    const char* f = strstr(ftsrc, "\n// cas10:"); const char* p = f ? strstr(f, pat) : NULL;
    if (!p) RET(-1);
    p += strlen(pat); while (*p == ' ') p++;
    const char* e = strchr(p, '\n'); int n = (int)(e - p); while (n && p[n - 1] == ' ') n--;
    if (n > a[3] - 1) n = a[3] - 1;
    wr(P, (uint32_t)a[2], p, (size_t)n); wr(P, (uint32_t)a[2] + (uint32_t)n, "", 1); RET(n);
}
static int h_prov(void* u, int32_t* st, int* sp) { (void)u; ARGS(1); (void)a; RET(1); }
static int h_open(void* u, int32_t* st, int* sp) { (void)u; ARGS(1); rds(P, (uint32_t)a[0], opened, 64); RET(1); }
static int h_print(void* u, int32_t* st, int* sp) { (void)u; ARGS(1); (void)a; return 0; }
/* wrap -> filetypes_format(name, out, max): the kernel's bridge */
static int h_format(void* u, int32_t* st, int* sp) {
    (void)u; ARGS(3); char n[64]; rds(P, (uint32_t)a[0], n, 64);
    nb_program* from = P;
    wr(FT, 30000, n, strlen(n) + 1);
    int32_t args[3] = { 30000, 30200, a[2] };
    int v = call(FT, "filetypes_format", args, 3);
    char out[64]; rds(FT, 30200, out, 64); wr(from, (uint32_t)a[1], out, strlen(out) + 1);
    RET(v);
}
/* wrap -> doc_free_name(want, name, nmax, file, fmax): doc.nb beside
 * it, the kernel's bridge (doc's own host calls read doc's memory) */
static nb_program* DOC;
static int h_date(void* u, int32_t* st, int* sp) { (void)u; ARGS(2); wr(P, (uint32_t)a[0], "20261207", 9); RET(8); }
static int h_zero(void* u, int32_t* st, int* sp) { *sp -= *(int*)u; st[(*sp)++] = 0; return 0; }
static int h_freename(void* u, int32_t* st, int* sp) {
    (void)u; ARGS(5); char n[64]; rds(P, (uint32_t)a[0], n, 64);
    nb_program* from = P; P = DOC;
    wr(DOC, 30000, n, strlen(n) + 1);
    int32_t args[5] = { 30000, 30200, a[2], 30400, a[4] };
    int v = call(DOC, "doc_free_name", args, 5);
    char nm[64], fl[32]; rds(DOC, 30200, nm, 64); rds(DOC, 30400, fl, 32);
    P = from; wr(P, (uint32_t)a[1], nm, strlen(nm) + 1); wr(P, (uint32_t)a[3], fl, strlen(fl) + 1);
    RET(v);
}
static int z1 = 1, z2 = 2, z3 = 3, z4 = 4, z5 = 5, z0 = 0;
static nb_program* load(const char* path, char** keep) {
    FILE* f = fopen(path, "rb"); char* src = malloc(1 << 20); size_t n = fread(src, 1, (1 << 20) - 1, f); src[n] = 0; fclose(f);
    if (keep) *keep = src;
    nb_module* m = nb_parse(src, path); nb_bytecode* bc = nb_emit_bytecode(m, 1);
    nb_host_binding hb[] = {
        { "host_card_list", 4, 1, h_list, 0 }, { "host_card_read", 5, 1, h_read, 0 }, { "host_card_append", 4, 1, h_append, 0 },
        { "host_card_delete", 2, 1, h_delete, 0 }, { "host_card_rescan", 0, 1, h_rescan, 0 }, { "host_kmod_index", 1, 1, h_kindex, 0 },
        { "host_cas10_get", 3, 1, h_cget, 0 }, { "host_cas10_str", 4, 1, h_cstr, 0 }, { "host_providers", 1, 1, h_prov, 0 },
        { "filetypes_format", 3, 1, h_format, 0 }, { "desktop_open", 1, 1, h_open, 0 }, { "host_print_str", 1, 0, h_print, 0 },
        { "doc_free_name", 5, 1, h_freename, 0 }, { "clock_date", 2, 1, h_date, 0 },
        { "host_data_read_at", 5, 1, h_zero, &z5 }, { "host_data_write", 4, 1, h_zero, &z4 }, { "host_cas10_put", 3, 0, h_print, 0 },
        { "host_cas9_get", 4, 1, h_zero, &z4 }, { "host_kmod_count", 0, 1, h_zero, &z0 }, { "host_kmod_name", 3, 1, h_zero, &z3 },
        { "host_time_ms", 0, 1, h_zero, &z0 },
    };
    (void)z1; (void)z2;
    nb_program* p = nb_program_link(bc, hb, (int)(sizeof hb / sizeof hb[0]));
    if (!p) { printf("%s: link failed\n", path); exit(1); }
    const nb_meta* meta = nb_module_meta(m); if (meta && meta->memory > 0) nb_program_set_initial_pages(p, meta->memory);
    return p;
}
static int wrapf(const char* d, const char* n) {
    wr(WR, 30000, d, strlen(d) + 1); wr(WR, 30100, n, strlen(n) + 1); opened[0] = 0;
    int32_t a[2] = { 30000, 30100 }; return call(WR, "wrap_file", a, 2);
}
/* the module file just made: parses with no errors, its header's values */
static const char* modfile(const char* fname) { cfile* f = find("MODULES", fname); return f ? (const char*)f->data : NULL; }
static int parses(const char* src, const char* fmt, const char* dec) {
    nb_module* m = nb_parse(src, "made"); if (!m || nb_module_error_count(m)) return 0;
    const nb_meta* meta = nb_module_meta(m);
    return meta && meta->format && !strcmp(meta->format, fmt) && meta->decoder && !strcmp(meta->decoder, dec);
}
/* the hex of block image, decoded: equal to the bytes? */
static int hex_is(const char* src, const unsigned char* want, int n) {
    const char* p = strstr(src, "\n// data image\n"); if (!p) return 0; p += 15;
    int k = 0, lines = 0;
    while (!strncmp(p, "//| ", 4)) {
        p += 4; const char* e = strchr(p, '\n'); int len = (int)(e - p);
        if (len > 64 || len % 2) return 0;
        for (int i = 0; i < len; i += 2) { unsigned v; sscanf(p + i, "%2x", &v); if (k >= n || want[k++] != v) return 0; }
        p = e + 1; lines++;
    }
    return k == n && lines == (n + 31) / 32 && !strncmp(p, "// cas10: 1\n", 12);
}
int main(int argc, char** argv) {
    if (argc < 4) return 2;
    FT = load(argv[1], &ftsrc);
    WR = load(argv[2], NULL);
    DOC = load(argv[3], NULL);
    printf("every file a module (filetypes, wrap)\n");
    add("DOCS", "HELLO.TXT", "Hello there.\r\nA second line\r\n\r\nlast, no newline", 47);
    CHECK(wrapf("DOCS", "HELLO.TXT") == 1 && !strcmp(opened, "hello") && rescans == 1, "a text file: made, loaded, its window opened");
    const char* t = modfile("HELLO0.NB");
    CHECK(t && strstr(t, "// name: hello\n") && strstr(t, "// category: document\n") &&
          strstr(t, "// data text\n//| Hello there.\n//| A second line\n//| \n//| last, no newline\n// cas10: 1\n") &&
          strstr(t, "// view: show text\n"), "  its lines readable in block text, CR LF cleaned, shown");
    CHECK(t && parses(t, "nb", "kernel"), "  it parses as NB, no errors");
    unsigned char jpg[10007]; for (int i = 0; i < (int)sizeof jpg; i++) jpg[i] = (unsigned char)(i * 97 + (i >> 7));
    jpg[0] = 0xFF; jpg[1] = 0xD8;
    add("DCIM", "IMG_0042.JPG", jpg, sizeof jpg);
    CHECK(wrapf("DCIM", "IMG_0042.JPG") == 1 && !strcmp(opened, "img_0042"), "a JPEG: made and opened");
    t = modfile("IMG_000.NB");
    CHECK(t && strstr(t, "// category: picture\n") && strstr(t, "(a jpeg picture, 10007 bytes)") && parses(t, "jpeg", "jpeg"),
          "  a picture module: format jpeg, decoder jpeg");
    CHECK(t && hex_is(t, jpg, sizeof jpg), "  its hex is the file, byte for byte, 64 digits a line");
    unsigned char png[300]; for (int i = 0; i < 300; i++) png[i] = (unsigned char)(255 - i);
    add("", "LOGO.PNG", png, sizeof png);
    CHECK(wrapf("", "LOGO.PNG") == 1 && (t = modfile("LOGO0.NB")) && parses(t, "png", "png") && hex_is(t, png, sizeof png),
          "a PNG in the top folder: format png");
    add("DOCS", "NOTES.TXT", "x\n", 2);
    CHECK(wrapf("DOCS", "NOTES.TXT") == 1 && !strcmp(opened, "notes-20261207") && (t = modfile("NOTES_0.NB")) && strstr(t, "// name: notes-20261207\n"),
          "a name already taken: the date after it (doc_free_name)");
    CHECK(wrapf("DOCS", "HELLO.TXT") == 1 && !strcmp(opened, "hello-20261207"), "the same file again: a second module, dated");
    CHECK(wrapf("DOCS", "HELLO.TXT") == 1 && !strcmp(opened, "hello-20261207-2"), "and again the same day: -2 after the date");
    add("DOCS", "2026-12.MD", "# dec\n", 6);
    CHECK(wrapf("DOCS", "2026-12.MD") == 1 && !strcmp(opened, "f2026_12"), "a name starting with a digit: f first, - as _");
    add("DOCS", "A.BIN", "zz", 2);
    int before = nfiles;
    CHECK(wrapf("DOCS", "A.BIN") == 0 && nfiles == before, "a type not in the table: 0, nothing written");
    CHECK(wrapf("DOCS", "NOPE.TXT") == -1, "a file that is not there: -1");
    max_bytes = 5000;
    CHECK(wrapf("DCIM", "IMG_0042.JPG") == -1, "bigger than max_bytes: -1");
    max_bytes = 8388608;
    add("DROP", "SKY.JPG", jpg, 600); add("DROP", "README", "no ext", 6); add("DROP", "TODO.TXT", "milk\n", 5);
    rescans = 0;
    call(WR, "wrap_init", 0, 0);
    CHECK(!find("DROP", "SKY.JPG") && !find("DROP", "TODO.TXT") && find("DROP", "README") && rescans == 2,
          "start: DROP's files made modules and gone; an unknown type stays");
    CHECK((t = modfile("SKY0.NB")) && hex_is(t, jpg, 600) && (t = modfile("TODO0.NB")) && strstr(t, "//| milk\n"), "  the modules from DROP");
    if (getenv("SHOW")) printf("%s\n", modfile("HELLO0.NB"));
    printf("%s\n", fails ? "SOME CHECKS FAILED" : "wrap: all checks pass");
    return fails != 0;
}
