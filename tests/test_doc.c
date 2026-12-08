/* test_doc.c: doc.nb, one way for every editor to keep its work. doc.nb
 * through the real parser and interpreter; the shell's modules, their
 * blocks and footers and the card are played here. Checked: New is the
 * editor's draft (nothing on the card); Save as makes a module of its
 * own (header made_by / decoder, the work in its block, readable as NB)
 * and the editor is then on it, the draft emptied; a taken name gets a
 * number; open again, the open list (made_by), back to the draft; a
 * second editor with its own doc_block; doc_due.
 *   usage: doctest modules/shell/doc.nb */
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

/* the shell's modules: name, made_by, blocks, footer */
typedef struct { char name[32], made_by[32]; char blk[6][24]; char* text[6]; int nb; char key[8][24], val[8][64]; int nk; } mod;
static mod mods[32]; static int nmods;
/* the card: MODULES only */
typedef struct { char name[16]; char* data; int n; } cfile;
static cfile files[32]; static int nfiles;
static nb_program* P;
static int now_ms;

static mod* findm(const char* n) { for (int i = 0; i < nmods; i++) if (!strcmp(mods[i].name, n)) return &mods[i]; return NULL; }
static mod* addm(const char* n) { mod* m = &mods[nmods++]; memset(m, 0, sizeof *m); snprintf(m->name, 32, "%s", n); return m; }
static char** block(mod* m, const char* b, int make) {
    for (int i = 0; i < m->nb; i++) if (!strcmp(m->blk[i], b)) return &m->text[i];
    if (!make) return NULL;
    snprintf(m->blk[m->nb], 24, "%s", b); m->text[m->nb] = strdup(""); return &m->text[m->nb++];
}
static const char* fget(mod* m, const char* k) { for (int i = 0; i < m->nk; i++) if (!strcmp(m->key[i], k)) return m->val[i]; return NULL; }
static void fput(mod* m, const char* k, const char* v) {
    for (int i = 0; i < m->nk; i++) if (!strcmp(m->key[i], k)) { snprintf(m->val[i], 64, "%s", v); return; }
    snprintf(m->key[m->nk], 24, "%s", k); snprintf(m->val[m->nk++], 64, "%s", v);
}
static cfile* findf(const char* n) { for (int i = 0; i < nfiles; i++) if (!strcasecmp(files[i].name, n)) return &files[i]; return NULL; }

static void rds(uint32_t a, char* out, int max) { size_t got = 0; nb_program_mem_read(P, a, (uint8_t*)out, (size_t)max, &got); out[max - 1] = 0; }
static void wr(uint32_t a, const void* s, size_t n) { nb_program_mem_write(P, a, (const uint8_t*)s, n); }

static int h_read_at(void* u, int32_t* st, int* sp) {
    (void)u; ARGS(5); char m[64], b[24]; rds(a[0], m, 64); rds(a[1], b, 24);
    mod* x = findm(m); char** t = x ? block(x, b, 0) : NULL; if (!t) RET(-1);
    int len = (int)strlen(*t), k = len - a[2]; if (k < 0) k = 0; if (k > a[4]) k = a[4];
    if (k) wr(a[3], *t + a[2], (size_t)k); RET(k);
}
static int h_write(void* u, int32_t* st, int* sp) {
    (void)u; ARGS(4); char m[64], b[24]; rds(a[0], m, 64); rds(a[1], b, 24);
    mod* x = findm(m); if (!x) RET(-1); char** t = block(x, b, 1);
    free(*t); *t = calloc(1, (size_t)a[3] + 1); size_t got = 0;
    if (a[3]) nb_program_mem_read(P, a[2], (uint8_t*)*t, (size_t)a[3], &got); RET(a[3]);
}
static int h_cstr(void* u, int32_t* st, int* sp) {
    (void)u; ARGS(4); char m[64], k[32]; rds(a[0], m, 64); rds(a[1], k, 32);
    mod* x = findm(m); const char* v = x ? fget(x, k) : NULL; if (!v) RET(-1);
    int n = (int)strlen(v); if (n > a[3] - 1) n = a[3] - 1; wr(a[2], v, (size_t)n); wr(a[2] + n, "", 1); RET(n);
}
static int h_cput(void* u, int32_t* st, int* sp) {
    (void)u; ARGS(3); char m[64], k[32], v[64]; rds(a[0], m, 64); rds(a[1], k, 32); rds(a[2], v, 64);
    mod* x = findm(m); if (x) fput(x, k, v); return 0;
}
static int h_cget(void* u, int32_t* st, int* sp) {
    (void)u; ARGS(3); char m[64], k[32]; rds(a[0], m, 64); rds(a[1], k, 32);
    mod* x = findm(m); const char* v = x ? fget(x, k) : NULL; RET(v ? atoi(v) : a[2]);
}
static int h_cas9(void* u, int32_t* st, int* sp) {
    (void)u; ARGS(4); char m[64], k[32]; rds(a[0], m, 64); rds(a[1], k, 32);
    mod* x = findm(m); if (!x || strcmp(k, "made_by") || !x->made_by[0]) RET(-1);
    int n = (int)strlen(x->made_by); wr(a[2], x->made_by, (size_t)n + 1); RET(n);
}
static int h_kindex(void* u, int32_t* st, int* sp) {
    (void)u; ARGS(1); char n[64]; rds(a[0], n, 64); for (int i = 0; i < nmods; i++) if (!strcmp(mods[i].name, n)) RET(i); RET(-1);
}
static int h_kcount(void* u, int32_t* st, int* sp) { (void)u; ARGS(0); (void)a; RET(nmods); }
/* as the shell's: no 0 after the name */
static int h_kname(void* u, int32_t* st, int* sp) {
    (void)u; ARGS(3); if (a[0] < 0 || a[0] >= nmods) RET(-1);
    int n = (int)strlen(mods[a[0]].name); wr(a[1], mods[a[0]].name, (size_t)n); RET(n);
}
static int h_card_read(void* u, int32_t* st, int* sp) {
    (void)u; ARGS(5); char n[16]; rds(a[1], n, 16); cfile* f = findf(n); if (!f) RET(-1);
    int k = f->n - a[2]; if (k < 0) k = 0; if (k > a[4]) k = a[4]; wr(a[3], f->data + a[2], (size_t)k); RET(k);
}
static int h_append(void* u, int32_t* st, int* sp) {
    (void)u; ARGS(4); char n[16]; rds(a[1], n, 16); cfile* f = findf(n);
    if (!f) { f = &files[nfiles++]; snprintf(f->name, 16, "%s", n); f->data = calloc(1, 1); }
    f->data = realloc(f->data, (size_t)(f->n + a[3] + 1)); size_t got = 0;
    nb_program_mem_read(P, a[2], (uint8_t*)f->data + f->n, (size_t)a[3], &got); f->n += a[3]; f->data[f->n] = 0; RET(a[3]);
}
/* load what is new in MODULES: name, made_by, blocks (lines "//| ") */
static int h_rescan(void* u, int32_t* st, int* sp) {
    (void)u; ARGS(0); (void)a;
    for (int i = 0; i < nfiles; i++) {
        const char* s = files[i].data; const char* p = strstr(s, "// name: "); if (!p) continue;
        char nm[32] = { 0 }; sscanf(p + 9, "%31s", nm); if (findm(nm)) continue;
        mod* m = addm(nm); p = strstr(s, "// made_by: "); if (p) sscanf(p + 12, "%31s", m->made_by);
        for (p = s; (p = strstr(p, "\n// data ")) != NULL; ) {
            char b[24] = { 0 }; sscanf(p + 9, "%23s", b); p = strchr(p + 1, '\n') + 1;
            char** t = block(m, b, 1); size_t n = 0; char* acc = calloc(1, 65536);
            while (!strncmp(p, "//|", 3)) { const char* q = p + 3; if (*q == ' ') q++;
                const char* e = strchr(q, '\n'); memcpy(acc + n, q, (size_t)(e - q)); n += (size_t)(e - q); acc[n++] = '\n'; p = e + 1; }
            free(*t); *t = acc;
        }
    }
    RET(1);
}
static int h_ms(void* u, int32_t* st, int* sp) { (void)u; ARGS(0); (void)a; RET(now_ms); }
/* clock.nb: the date known or not */
static int have_date = 1;
static int h_prov(void* u, int32_t* st, int* sp) { (void)u; ARGS(1); char n[32]; rds(a[0], n, 32); RET(have_date && !strcmp(n, "clock_date")); }
static int h_date(void* u, int32_t* st, int* sp) { (void)u; ARGS(2); wr(a[0], "20261207", 9); RET(8); }

static int32_t call(const char* fn, int32_t* args, int n) {
    nb_interp_opts o = { 0 }; o.instructions_max = 200000000;
    nb_interp_result r = nb_interp_call(P, fn, args, n, &o);
    if (r.trapped) { printf("  trap in %s: %s\n", fn, o.trap_msg); fails++; }
    return r.value;
}
/* the editor's strings, put into doc's memory as the bridge would */
static int32_t s1(const char* s) { wr(40000, s, strlen(s) + 1); return 40000; }
static int32_t s2(const char* s) { wr(40200, s, strlen(s) + 1); return 40200; }
static char outb[128];
static const char* ask(const char* fn, const char* ed) {
    int32_t ar[3] = { s1(ed), 40400, 128 }; int n = call(fn, ar, 3); rds(40400, outb, 128); if (n < 0) outb[0] = 0; return outb;
}
static const char* listed(const char* ed, int i) {
    int32_t ar[4] = { s1(ed), i, 40400, 128 }; int n = call("doc_list", ar, 4); rds(40400, outb, 128); if (n < 0) return "(end)"; return outb;
}
static int save_as(const char* ed, const char* nm) { int32_t ar[2] = { s1(ed), s2(nm) }; return call("doc_save_as", ar, 2); }
static int open_(const char* ed, const char* nm) { int32_t ar[2] = { s1(ed), s2(nm) }; return call("doc_open", ar, 2); }
static int new_(const char* ed) { int32_t ar[1] = { s1(ed) }; return call("doc_new", ar, 1); }
/* the editor writes its work where doc says (its own host_data_write) */
static void edit(const char* ed, const char* text) {
    char m[64], b[24]; snprintf(m, 64, "%s", ask("doc_module", ed)); snprintf(b, 24, "%s", ask("doc_block", ed));
    char** t = block(findm(m), b, 1); free(*t); *t = strdup(text);
}
static const char* work(const char* ed) {
    char m[64], b[24]; snprintf(m, 64, "%s", ask("doc_module", ed)); snprintf(b, 24, "%s", ask("doc_block", ed));
    char** t = block(findm(m), b, 0); return t ? *t : "(none)";
}

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    FILE* f = fopen(argv[1], "rb"); char* src = malloc(1 << 20); size_t n = fread(src, 1, (1 << 20) - 1, f); src[n] = 0; fclose(f);
    nb_module* m = nb_parse(src, argv[1]); nb_bytecode* bc = nb_emit_bytecode(m, 1);
    nb_host_binding hb[] = {
        { "host_data_read_at", 5, 1, h_read_at, 0 }, { "host_data_write", 4, 1, h_write, 0 },
        { "host_cas10_str", 4, 1, h_cstr, 0 }, { "host_cas10_put", 3, 0, h_cput, 0 }, { "host_cas10_get", 3, 1, h_cget, 0 },
        { "host_cas9_get", 4, 1, h_cas9, 0 }, { "host_kmod_index", 1, 1, h_kindex, 0 }, { "host_kmod_count", 0, 1, h_kcount, 0 },
        { "host_kmod_name", 3, 1, h_kname, 0 }, { "host_card_read", 5, 1, h_card_read, 0 },
        { "host_card_append", 4, 1, h_append, 0 }, { "host_card_rescan", 0, 1, h_rescan, 0 }, { "host_time_ms", 0, 1, h_ms, 0 },
        { "host_providers", 1, 1, h_prov, 0 }, { "clock_date", 2, 1, h_date, 0 },
    };
    P = nb_program_link(bc, hb, 15);
    if (!P) { printf("doc: link failed\n"); return 1; }
    addm("doc"); fput(findm("doc"), "save_ms", "2000");
    addm("sheet"); addm("ide"); fput(findm("ide"), "doc_block", "source"); fput(findm("ide"), "doc_category", "program");
    addm("notes");

    printf("doc.nb\n");
    new_("sheet");
    CHECK(!strcmp(ask("doc_module", "sheet"), "sheet") && !strcmp(ask("doc_block", "sheet"), "draft"), "New: the work is the editor's own block draft");
    edit("sheet", "a,b,c\n1,2,3\n");
    CHECK(nfiles == 0, "editing a draft writes nothing new on the card");
    CHECK(save_as("sheet", "Budget 2027!") == 1, "Save as makes a module");
    CHECK(!strcmp(ask("doc_module", "sheet"), "budget_2027_") && !strcmp(ask("doc_block", "sheet"), "text"), "the editor is now on it (name cleaned), block text");
    CHECK(nfiles == 1 && !strcmp(files[0].name, "BUDGET0.NB"), "its file is 8.3 (BUDGET0.NB)");
    CHECK(!strcmp(work("sheet"), "a,b,c\n1,2,3\n"), "its block holds the work, line for line");
    CHECK(strstr(files[0].data, "// made_by: sheet\n") && strstr(files[0].data, "// decoder: sheet\n") &&
          strstr(files[0].data, "// category: document\n"), "header: made_by, decoder (opened by its editor), category");
    CHECK(!strcmp(*block(findm("sheet"), "draft", 0), ""), "the draft is emptied");
    CHECK(strstr(files[0].data, "// group: sheet_files\n") && strstr(files[0].data, "// icon_show: 0\n") &&
          strstr(files[0].data, "// view: show text\n"), "footer: in the group sheet_files (a folder), shown as text");
    { mod* nt = addm("note"); fput(nt, "doc_view", "text text"); fput(nt, "doc_decoder", "kernel"); fput(nt, "doc_group", "notebook");
      new_("note"); edit("note", "Shopping\nmilk\n");
      CHECK(save_as("note", "Shopping") == 1 && findf("SHOPPI0.NB"), "notes-like editor: saved");
      const char* d = findf("SHOPPI0.NB")->data;
      CHECK(strstr(d, "// decoder: kernel\n") && strstr(d, "// view: text text\n") && strstr(d, "// group: notebook\n"),
            "its doc_view, doc_decoder and doc_group are used"); }
    { nb_module* mm = nb_parse(files[0].data, "BUDGET0.NB"); CHECK(mm && nb_module_error_count(mm) == 0, "the module made parses as NB"); }
    edit("sheet", "a,b,c\n9,9,9\n");
    CHECK(!strcmp(*block(findm("budget_2027_"), "text", 0), "a,b,c\n9,9,9\n"), "editing it now writes into the saved module");
    CHECK(!strcmp(*block(findm("sheet"), "~status", 0), "saved as budget_2027_"), "the editor's status line: saved as NAME");
    CHECK(save_as("sheet", "budget 2027!") == -2 && nfiles == 2 && !strcmp(ask("doc_module", "sheet"), "budget_2027_") &&
          !strcmp(*block(findm("sheet"), "~status", 0), "the name is taken: budget_2027_"), "an editor's taken name: refused, nothing made, said in its status line");
    CHECK(save_as("sheet", "notes") == -2, "any module's name is taken, not only the editor's own");
    {   /* a file dropped for wrapping: the date after a taken name */
        char nm[64], fl[32]; int32_t ar[5] = { s1("Budget 2027!"), 40400, 64, 40600, 32 };
        int r = call("doc_free_name", ar, 5); rds(40400, nm, 64); rds(40600, fl, 32);
        CHECK(r == 1 && !strcmp(nm, "budget_2027_-20261207") && !strcmp(fl, "BUDGET1.NB"), "doc_free_name: a taken name gets the date, a free 8.3 file");
        addm("budget_2027_-20261207"); r = call("doc_free_name", ar, 5); rds(40400, nm, 64);
        CHECK(r == 1 && !strcmp(nm, "budget_2027_-20261207-2"), "the date taken too: -2 after it");
        have_date = 0; r = call("doc_free_name", ar, 5); rds(40400, nm, 64);
        CHECK(r == 1 && !strcmp(nm, "budget_2027_-copy"), "no clock: -copy, a word of its own (not a bare number)");
        addm("budget_2027_-copy"); r = call("doc_free_name", ar, 5); rds(40400, nm, 64);
        CHECK(r == 1 && !strcmp(nm, "budget_2027_-copy-2"), "no clock, -copy taken: -copy-2");
        have_date = 1;
        strcpy(findm("budget_2027_-copy")->name, "x_gone2");
        ar[0] = s1("fresh"); r = call("doc_free_name", ar, 5); rds(40400, nm, 64);
        CHECK(r == 1 && !strcmp(nm, "fresh"), "a free name stays as it is");
        strcpy(findm("budget_2027_-20261207")->name, "x_gone");
    }
    CHECK(save_as("sheet", "budget 2027 b") == 1 && !strcmp(ask("doc_module", "sheet"), "budget_2027_b"), "another name: made (save as of an open one: a copy)");
    CHECK(!strcmp(work("sheet"), "a,b,c\n9,9,9\n") && !strcmp(*block(findm("budget_2027_"), "text", 0), "a,b,c\n9,9,9\n"), "the copy has the work, the first is kept");
    CHECK(!strcmp(listed("sheet", 0), "budget_2027_") && !strcmp(listed("sheet", 1), "budget_2027_b") && !strcmp(listed("sheet", 2), "(end)"), "doc_list: the editor's modules (made_by)");
    {
        static char fb[512];
        int32_t af[3] = { s1("sheet"), 40400, 400 };
        int fn = call("doc_files", af, 3);
        rds(40400, fb, 400);
        CHECK(fn > 0 && !strcmp(fb, "[ budget_2027_ ]\n[ budget_2027_b ]\n"),
              "doc_files: a [ name ] row for each file the editor can open");
    }
    have_date = 0;
    CHECK(save_as("sheet", "no clock note") == 1 && !strcmp(ask("doc_module", "sheet"), "no_clock_note"), "save as with no clock: made all the same");
    have_date = 1;
    CHECK(open_("sheet", "budget_2027_") == 1 && !strcmp(ask("doc_module", "sheet"), "budget_2027_"), "open again for editing");
    CHECK(open_("sheet", "nothere") == 0, "a module that is not there: not opened");
    CHECK(open_("sheet", "notes") == 0 && !strcmp(ask("doc_module", "sheet"), "budget_2027_"), "a module with no block for the work: not opened");
    CHECK(open_("sheet", "sheet") == 1 && !strcmp(ask("doc_block", "sheet"), "draft"), "opening the editor itself: the draft");
    /* a second editor, its own block and category */
    new_("ide"); edit("ide", "box 1 2 3\n");
    CHECK(save_as("ide", "9lives") == 1 && !strcmp(ask("doc_module", "ide"), "d9lives") && !strcmp(ask("doc_block", "ide"), "source"), "another editor: its doc_block (source), a letter first");
    CHECK(strstr(findf("D9LIVE0.NB")->data, "// data source\n//| box 1 2 3\n// end source") && strstr(findf("D9LIVE0.NB")->data, "// category: program"), "its block and doc_category");
    CHECK(!strcmp(listed("ide", 0), "d9lives") && !strcmp(listed("ide", 1), "(end)"), "each editor lists only its own");
    /* an editor whose draft is its own block source (the IDE's), and a
     * module whose made_by is in its footer (a compiled program) */
    { mod* e = addm("forge"); fput(e, "doc_draft", "source"); fput(e, "doc_block", "source");
      char** s = block(e, "source", 1); free(*s); *s = strdup("old text\n");
      new_("forge");
      CHECK(!strcmp(ask("doc_block", "forge"), "source") && !strcmp(*block(e, "source", 0), ""), "doc_draft: the draft is the editor's own block source, emptied by New");
      mod* p = addm("prog1"); fput(p, "made_by", "forge"); char** ps = block(p, "source", 1); free(*ps); *ps = strdup("x\n");
      CHECK(!strcmp(listed("forge", 0), "prog1") && !strcmp(listed("forge", 1), "(end)"), "made_by in the footer is listed too");
      CHECK(open_("forge", "prog1") == 1 && !strcmp(ask("doc_module", "forge"), "prog1"), "and opens for editing"); }
    /* a module gone: back to the draft */
    strcpy(findm("d9lives")->name, "gone");
    CHECK(!strcmp(ask("doc_module", "ide"), "ide"), "its module gone: the editor is on its draft");
    now_ms = 10000;
    { int32_t ar[1] = { 9000 }; CHECK(call("doc_due", ar, 1) == 0, "doc_due: 1 s after a change, not yet"); }
    { int32_t ar[1] = { 8000 }; CHECK(call("doc_due", ar, 1) == 1, "doc_due: 2 s after, write it"); }
    printf(fails ? "doc: %d FAILED\n" : "doc: all passed\n", fails);
    return fails ? 1 : 0;
}
