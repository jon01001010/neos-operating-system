/* test_sheet.c: sheet.nb (the small spreadsheet) through the real parser
 * and interpreter, with field.nb and exprcalc.nb beside it (their calls
 * bridged as the kernel does: str/buf copied in, out copied back) and
 * doc.nb, the desktop and the shell's blocks and footers played here.
 * Checked: typing into a cell (Enter keeps it and goes down), numbers,
 * text, a formula with cell names, SUM over a block, a formula on a
 * formula, a fault and a cycle shown as #ERR, a tap picks a cell, Esc
 * puts a cell back, the work kept as lines in the draft, read again into
 * an empty sheet, SAVE-AS named by A1, OPEN lists the saved sheets and a
 * tap there opens one, NEW, sheet_launch.
 *   usage: sheettest sheet.nb field.nb exprcalc.nb */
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

/* the programs: 0 sheet, 1 field, 2 exprcalc */
static nb_program* PR[3];
static const char* PN[3] = { "sheet", "field", "exprcalc" };

/* the shell's blocks and the sheet's footer */
typedef struct { char mod[32], blk[24]; char* text; } blk;
static blk blks[64]; static int nblks;
static char view[64] = "show ~grid", opened[32];
static char* bget(const char* m, const char* b, int make) {
    for (int i = 0; i < nblks; i++) if (!strcmp(blks[i].mod, m) && !strcmp(blks[i].blk, b)) return blks[i].text;
    if (!make) return NULL;
    blk* x = &blks[nblks++]; snprintf(x->mod, 32, "%s", m); snprintf(x->blk, 24, "%s", b); x->text = strdup(""); return x->text;
}
static void bset(const char* m, const char* b, const char* t, int n) {
    bget(m, b, 1);
    for (int i = 0; i < nblks; i++) if (!strcmp(blks[i].mod, m) && !strcmp(blks[i].blk, b)) {
        free(blks[i].text); blks[i].text = calloc(1, (size_t)n + 1); memcpy(blks[i].text, t, (size_t)n); }
}

static void rds(nb_program* p, uint32_t a, char* out, int max) {
    size_t g; int i = 0; uint8_t c = 1;
    while (c && i < max - 1) { nb_program_mem_read(p, a + (uint32_t)i, &c, 1, &g); out[i++] = (char)c; } out[i] = 0;
}
static void wr(nb_program* p, uint32_t a, const void* s, size_t n) { nb_program_mem_write(p, a, (const uint8_t*)s, n); }
#define ME ((nb_program*)PR[(intptr_t)u])

static int h_read_at(void* u, int32_t* st, int* sp) {
    ARGS(5); char m[64], b[24]; rds(ME, (uint32_t)a[0], m, 64); rds(ME, (uint32_t)a[1], b, 24);
    char* t = bget(m, b, 0); if (!t) RET(-1);
    int len = (int)strlen(t), k = len - a[2]; if (k < 0) k = 0; if (k > a[4]) k = a[4];
    if (k) { wr(ME, (uint32_t)a[3], t + a[2], (size_t)k); } RET(k);
}
static int h_write(void* u, int32_t* st, int* sp) {
    ARGS(4); char m[64], b[24]; rds(ME, (uint32_t)a[0], m, 64); rds(ME, (uint32_t)a[1], b, 24);
    char* t = calloc(1, (size_t)a[3] + 1); size_t g;
    if (a[3]) nb_program_mem_read(ME, (uint32_t)a[2], (uint8_t*)t, (size_t)a[3], &g);
    bset(m, b, t, a[3]); free(t); RET(a[3]);
}
static int h_cput(void* u, int32_t* st, int* sp) {
    ARGS(3); char k[32], v[64]; rds(ME, (uint32_t)a[1], k, 32); rds(ME, (uint32_t)a[2], v, 64);
    if (!strcmp(k, "view")) snprintf(view, sizeof view, "%s", v); return 0;
}
static int h_cstr(void* u, int32_t* st, int* sp) {
    ARGS(4); char k[32]; rds(ME, (uint32_t)a[1], k, 32);
    if (strcmp(k, "view")) RET(-1);
    int n = (int)strlen(view); wr(ME, (uint32_t)a[2], view, (size_t)n + 1); RET(n);
}
static int h_cnum(void* u, int32_t* st, int* sp) { (void)u; ARGS(4); RET(a[2]); }
static int h_open(void* u, int32_t* st, int* sp) { ARGS(1); rds(ME, (uint32_t)a[0], opened, 32); RET(1); }
static int h_stub(void* u, int32_t* st, int* sp) { *sp -= *(int*)u; st[(*sp)++] = 0; return 0; }

/* doc.nb, played: the sheet's target module/block, saved sheets */
static char target[32] = "sheet";
static char saved[8][32]; static int nsaved;
static int put_out(void* u, uint32_t at, int max, const char* s) {
    int n = (int)strlen(s); if (n > max - 1) n = max - 1; wr(ME, at, s, (size_t)n); wr(ME, at + (uint32_t)n, "", 1); return n;
}
static int d_new(void* u, int32_t* st, int* sp) { (void)u; ARGS(1); (void)a; snprintf(target, 32, "sheet"); bset("sheet", "draft", "", 0); RET(1); }
static int d_module(void* u, int32_t* st, int* sp) { ARGS(3); RET(put_out(u, (uint32_t)a[1], a[2], target)); }
static int d_block(void* u, int32_t* st, int* sp) { ARGS(3); RET(put_out(u, (uint32_t)a[1], a[2], strcmp(target, "sheet") ? "text" : "draft")); }
static int d_save_as(void* u, int32_t* st, int* sp) {
    ARGS(2); char n[32]; rds(ME, (uint32_t)a[1], n, 32);
    for (char* c = n; *c; c++) if (*c >= 'A' && *c <= 'Z') *c += 32; else if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9'))) *c = '_';
    for (int i = 0; i < nsaved; i++) if (!strcmp(saved[i], n)) RET(-2);   /* never two of one name */
    char* w = bget(target, strcmp(target, "sheet") ? "text" : "draft", 1);
    bset(n, "text", w, (int)strlen(w)); snprintf(saved[nsaved++], 32, "%s", n);
    if (!strcmp(target, "sheet")) bset("sheet", "draft", "", 0);
    snprintf(target, 32, "%s", n); RET(1);
}
static int d_open(void* u, int32_t* st, int* sp) {
    ARGS(2); char n[32]; rds(ME, (uint32_t)a[1], n, 32);
    for (int i = 0; i < nsaved; i++) if (!strcmp(saved[i], n)) { snprintf(target, 32, "%s", n); RET(1); }
    RET(0);
}
static int d_list(void* u, int32_t* st, int* sp) { ARGS(4); if (a[1] < 0 || a[1] >= nsaved) RET(-1); RET(put_out(u, (uint32_t)a[2], a[3], saved[a[1]])); }
static int d_files(void* u, int32_t* st, int* sp) {
    ARGS(3); char o[1024] = ""; for (int i = 0; i < nsaved; i++) { strcat(o, "[ "); strcat(o, saved[i]); strcat(o, " ]\n"); }
    if (!nsaved) RET(0); RET(put_out(u, (uint32_t)a[1], a[2], o));
}

/* a call into field or exprcalc: copied to the top of its memory */
typedef struct { int prog; const char* fn; const char* types; int n; } bridge;
static int32_t pcall(int p, const char* fn, int32_t* args, int n) {
    nb_interp_opts o = { 0 }; o.instructions_max = 200000000;
    nb_interp_result r = nb_interp_call(PR[p], fn, args, n, &o);
    if (r.trapped) { printf("  trap in %s: %s\n", fn, o.trap_msg); fails++; }
    return r.value;
}
static int h_bridge(void* u, int32_t* st, int* sp) {
    bridge* b = u; ARGS(b->n);
    nb_program* from = PR[0]; nb_program* to = PR[b->prog];
    uint32_t top = (uint32_t)nb_program_mem_size(to) - 16384, at = top;
    int32_t x[8]; uint32_t back[8] = { 0 };
    for (int i = 0; i < b->n; i++) {
        char t = b->types[i]; x[i] = a[i];
        if (t == 's' || t == 'b' || t == 'o') {
            static uint8_t buf[4096]; size_t g = 0, len;
            if (t == 's') { char s[4096]; rds(from, (uint32_t)a[i], s, 4096); len = strlen(s) + 1; memcpy(buf, s, len); }
            else { len = (size_t)a[i + 1]; nb_program_mem_read(from, (uint32_t)a[i], buf, len, &g); }
            wr(to, at, buf, len); x[i] = (int32_t)at; if (t == 'o') back[i] = (uint32_t)len; at += 4096;
        }
    }
    int32_t r = pcall(b->prog, b->fn, x, b->n);
    for (int i = 0; i < b->n; i++) if (back[i]) {
        static uint8_t buf[4096]; size_t g; nb_program_mem_read(to, (uint32_t)x[i], buf, back[i], &g); wr(from, (uint32_t)a[i], buf, back[i]);
    }
    RET(r);
}
static bridge BR[] = {
    { 1, "field_key", "bioii", 5 }, { 1, "field_show", "bioii", 5 }, { 1, "field_put", "oisii", 5 },
    { 2, "exprcalc_calc", "s", 1 }, { 2, "exprcalc_calc_error", "", 0 },
};

static char src[3][1 << 20];
static nb_program* load(int p, const char* path, nb_host_binding* hb, int nh) {
    FILE* f = fopen(path, "rb"); if (!f) { printf("no %s\n", path); exit(2); }
    size_t n = fread(src[p], 1, sizeof src[p] - 1, f); src[p][n] = 0; fclose(f);
    nb_module* m = nb_parse(src[p], path);
    nb_program* P = nb_program_link(nb_emit_bytecode(m, 1), hb, nh);
    if (!P) { printf("%s: link failed\n", path); exit(1); }
    const nb_meta* meta = nb_module_meta(m); if (meta && meta->memory > 0) nb_program_set_initial_pages(P, meta->memory);
    /* its blocks, as the shell keeps them */
    for (const char* q = src[p]; (q = strstr(q, "\n// data ")) != NULL; ) {
        char b[24] = { 0 }; sscanf(q + 9, "%23s", b); q = strchr(q + 1, '\n') + 1;
        char* acc = calloc(1, 65536); size_t k = 0;
        while (!strncmp(q, "//|", 3)) { const char* s = q + 3; if (*s == ' ') s++;
            const char* e = strchr(s, '\n'); memcpy(acc + k, s, (size_t)(e - s)); k += (size_t)(e - s); acc[k++] = '\n'; q = e + 1; }
        bset(PN[p], b, acc, (int)k); free(acc);
    }
    return P;
}

static int32_t call(const char* fn, int32_t* args, int n) { return pcall(0, fn, args, n); }
static void tick(void) { call("sheet_tick", 0, 0); }
static const char* screen(void) { tick(); const char* g = bget("sheet", "~grid", 0); return g ? g : ""; }
static void key(int k) { int32_t a = k; call("sheet_key", &a, 1); }
static void type(const char* s) { while (*s) key((unsigned char)*s++); }
static void tap(int col, int row) { int32_t a[2] = { col, row }; call("sheet_click", a, 2); }
static void button(int i) { int32_t a = i; call("sheet_button", &a, 1); }
/* the row of the grid for row r (1..9) */
static const char* row(int r) {
    static char line[256]; const char* s = screen(); for (int i = 0; i < r + 2 && s; i++) { s = strchr(s, '\n'); if (s) s++; }
    if (!s) return ""; int n = 0; while (s[n] && s[n] != '\n' && n < 255) { line[n] = s[n]; n++; } line[n] = 0; return line;
}

int main(int argc, char** argv) {
    if (argc < 4) { printf("usage: sheettest sheet.nb field.nb exprcalc.nb\n"); return 2; }
    static int zero = 0, four = 4;
    nb_host_binding hf[] = { { "host_cas10_num", 4, 1, h_cnum, (void*)1 } };
    PR[1] = load(1, argv[2], hf, 1);
    nb_host_binding he[] = { { "host_data_read_at", 5, 1, h_read_at, (void*)2 } };
    PR[2] = load(2, argv[3], he, 1);
    pcall(2, "exprcalc__nb_init", 0, 0);
    (void)zero; (void)four;
    nb_host_binding hs[] = {
        { "host_data_read_at", 5, 1, h_read_at, (void*)0 }, { "host_data_write", 4, 1, h_write, (void*)0 },
        { "host_cas10_put", 3, 0, h_cput, (void*)0 }, { "host_cas10_str", 4, 1, h_cstr, (void*)0 },
        { "field_key", 5, 1, h_bridge, &BR[0] }, { "field_show", 5, 1, h_bridge, &BR[1] }, { "field_put", 5, 0, h_bridge, &BR[2] },
        { "exprcalc_calc", 1, 1, h_bridge, &BR[3] }, { "exprcalc_calc_error", 0, 1, h_bridge, &BR[4] },
        { "doc_new", 1, 1, d_new, (void*)0 }, { "doc_open", 2, 1, d_open, (void*)0 }, { "doc_save_as", 2, 1, d_save_as, (void*)0 },
        { "doc_module", 3, 1, d_module, (void*)0 }, { "doc_block", 3, 1, d_block, (void*)0 },
        { "doc_files", 3, 1, d_files, (void*)0 }, { "doc_list", 4, 1, d_list, (void*)0 },
        { "desktop_open", 1, 1, h_open, (void*)0 },
    };
    PR[0] = load(0, argv[1], hs, (int)(sizeof hs / sizeof hs[0]));
    (void)h_stub;

    printf("sheet: a small spreadsheet\n");
    const char* s = screen();
    CHECK(strstr(s, "File: a new sheet") && strstr(s, "\nA1: ") && strstr(s, "[ ]  [A]  [B]  [C]  [D]  [E]") && strstr(row(1), "[1]  [>  ]"),
          "a new sheet: the file line, A1 chosen, the column names");
    type("Budget\r");
    CHECK(strstr(row(1), "[ Budget ]") && strstr(screen(), "\nA2: "), "text typed into A1, Enter: kept, A2 chosen");
    type("10\r"); type("20\r"); type("12\r");
    type("=SUM(A2:A4)\r");
    CHECK(strstr(row(5), "[ 42 ]") != 0, "=SUM(A2:A4): 42");
    tap(2, 4);                         /* B2 */
    CHECK(strstr(screen(), "\nB2: ") != 0, "a tap on a cell picks it");
    type("=a2*3+a5\r");
    CHECK(strstr(row(2), "[ 72 ]") != 0, "=a2*3+a5 (small letters): 72");
    tap(3, 4); type("=max(B2, 100) / 2\r");
    CHECK(strstr(row(2), "[ 50 ]") != 0, "a formula on a formula with max(): 50");
    tap(4, 4); type("=A2/0\r");
    tap(5, 4); type("=E2+1\r");
    CHECK(strstr(row(2), "[ #ERR ]  [ #ERR ]") != 0, "a fault and a cell that reaches itself: #ERR");
    tap(1, 4); type("99"); key(27);
    CHECK(strstr(row(2), "[> 10 ]") != 0, "Esc: the cell as it was");
    key(127); type("2"); key(27); key(127); type("3"); key(1); key(2);
    CHECK(strstr(row(2), "[> 13 ]") != 0, "Backspace edits what is there");
    type("11"); key(2);
    CHECK(strstr(row(5), "[ 43 ]") && strstr(row(2), "[ 11 ]"), "Down keeps what was typed; the sum follows");
    const char* d = bget("sheet", "draft", 0);
    CHECK(d && strstr(d, "A1=Budget\n") && strstr(d, "A5==SUM(A2:A4)\n") && strstr(d, "B2==a2*3+a5\n"), "the work: a line a cell in the draft");
    button(1);
    s = screen();
    CHECK(nsaved == 1 && !strcmp(saved[0], "budget") && strstr(s, "File: budget"), "SAVE-AS: a sheet of its own named by A1, the sheet on it");
    CHECK(bget("budget", "text", 0) && strstr(bget("budget", "text", 0), "A1=Budget") && strstr(row(5), "[ 43 ]"), "the saved sheet holds the work");
    tap(1, 4); type("1\r");
    CHECK(strstr(bget("budget", "text", 0), "A2=1\n") && !strstr(bget("sheet", "draft", 0), "A2=1"), "typing in it writes the saved one");
    button(0);
    CHECK(strstr(screen(), "File: a new sheet") && strstr(row(1), "[>  ]") && !strstr(screen(), "Budget"), "NEW: an empty sheet on the draft");
    type("Budget\r"); button(1);
    CHECK(nsaved == 1 && strstr(screen(), "File: a new sheet") && strstr(row(1), "[ Budget ]"), "SAVE-AS with a taken name: refused, the sheet stays as it was");
    button(2);
    const char* fl = bget("sheet", "~files", 0);
    CHECK(!strcmp(view, "show ~files") && fl && strstr(fl, "Open a sheet:\n[ budget ]\n[ Back ]"), "OPEN: the saved sheets and Back");
    tap(0, 1);
    CHECK(!strcmp(view, "show ~grid") && strstr(screen(), "File: budget") && strstr(row(2), " 1 ]"), "a tap on one: it opens");
    button(0);
    int32_t nm = 0; { char b[] = "budget"; wr(PR[0], 60000, b, sizeof b); nm = 60000; }
    int r = call("sheet_launch", &nm, 1);
    CHECK(r == 1 && !strcmp(opened, "sheet") && strstr(screen(), "File: budget"), "sheet_launch: the desktop opens a saved sheet here");
    printf("%s\n", fails ? "FAILED" : "all OK");
    return fails ? 1 : 0;
}
