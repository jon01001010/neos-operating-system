/* test_agentdo.c: the agent's hands on the watch (agentdo.nb) through the
 * real parser and interpreter. The shell is played here: two modules'
 * texts, the loader (host_replace_source keeps what it was given), data
 * blocks, footer values, and claudeapi's api_tool_line serving the line
 * in pieces. Checked: help, modules, read with numbers and more, get,
 * set, edit (once / not found / twice), write, undo, a line longer than
 * one call carries. */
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
static void rds(uint32_t a, char* out, int max) { size_t got = 0; nb_program_mem_read(P, a, (uint8_t*)out, (size_t)max, &got); out[max - 1] = 0; }
static void wr(uint32_t a, const void* s, size_t n) { nb_program_mem_write(P, a, (const uint8_t*)s, n); }

static char calc[70000], other[2000], loaded[70000], lastmsg[256], blocks[4][70000], bname[4][32], fval[256];
static int nblocks, loads;
static char line[70000];
static int linen, pieces;
/* settings stands for a parked module (A FULL CARD): the shell holds
 * only its header; its whole text is read back from its file when asked
 * for (host_mod_text), and the shell knows it by name (host_cas9_get) */
static char parked[400] = "// cas9: 1\n// name: settings\n// category: system\n\nexport func settings_tick\nend\n// cas10: 1\n// park: 1\n";
static int file_reads;
static char* mod_text(const char* name) {
    if (!strcmp(name, "settings")) { file_reads++; return parked; }
    return !strcmp(name, "calc") ? calc : !strcmp(name, "notes") ? other : 0;
}
static int h_tool_line(void* u, int32_t* st, int* sp) {
    ARGS(3); int off = a[0], n = linen - off; if (n > a[2]) n = a[2]; if (n < 0) n = 0;
    if (a[2] > 4096) { printf("  a piece asked bigger than a call carries\n"); fails++; }
    wr((uint32_t)a[1], line + off, (size_t)n); pieces++; RET(n);
}
/* as the kernel's: the name's bytes only, no 0 after it (host_kreg.c);
 * a long name first, a shorter one after */
static int h_kcount(void* u, int32_t* st, int* sp) { ARGS(0); (void)a; RET(4); }
static int h_kname(void* u, int32_t* st, int* sp) {
    ARGS(3); const char* nm[] = { "settings", "host_log", "calc", "notes" }; if (a[0] < 0 || a[0] > 3) RET(-1);
    int n = (int)strlen(nm[a[0]]); if (n > a[2]) n = a[2];
    wr((uint32_t)a[1], nm[a[0]], (size_t)n); RET(n);
}
/* host_cas9_get(mod, key, out, max): the header's name for a module the
 * shell has (awake or parked), -1 for a C service */
static int h_cas9(void* u, int32_t* st, int* sp) {
    ARGS(4); char n[64], k[24]; rds((uint32_t)a[0], n, 64); rds((uint32_t)a[1], k, 24);
    if (strcmp(k, "name") || (strcmp(n, "calc") && strcmp(n, "notes") && strcmp(n, "settings"))) RET(-1);
    wr((uint32_t)a[2], n, strlen(n) + 1); RET((int)strlen(n));
}
static int h_lines(void* u, int32_t* st, int* sp) { ARGS(1); char n[64]; rds((uint32_t)a[0], n, 64); RET(mod_text(n) ? 1 : -1); }
static int h_text(void* u, int32_t* st, int* sp) {
    ARGS(4); char n[64]; rds((uint32_t)a[0], n, 64); char* t = mod_text(n); if (!t) RET(-1);
    int len = (int)strlen(t), k = len - a[1]; if (k < 0) k = 0; if (k > a[3]) k = a[3]; if (k > 9000) k = 9000; /* several reads */
    wr((uint32_t)a[2], t + a[1], (size_t)k); RET(k);
}
static int h_cstr(void* u, int32_t* st, int* sp) {
    ARGS(4); char k[32]; rds((uint32_t)a[1], k, 32);
    if (!strcmp(k, "bg")) { wr((uint32_t)a[2], fval, strlen(fval) + 1); RET((int)strlen(fval)); } RET(-1);
}
static int h_cput(void* u, int32_t* st, int* sp) { ARGS(3); char k[32]; rds((uint32_t)a[1], k, 32); if (!strcmp(k, "bg")) rds((uint32_t)a[2], fval, sizeof fval); return 0; }
static int h_replace(void* u, int32_t* st, int* sp) {
    ARGS(2); size_t got = 0; nb_program_mem_read(P, (uint32_t)a[0], (uint8_t*)loaded, (size_t)a[1], &got); loaded[a[1]] = 0; loads++;
    if (!strstr(loaded, "// name: calc")) { snprintf(lastmsg, sizeof lastmsg, "NB text needs a `// name:` line"); RET(-1); }
    snprintf(lastmsg, sizeof lastmsg, "loaded calc: %d bytes of NB", a[1]); memcpy(calc, loaded, (size_t)a[1] + 1); RET(0);
}
static int h_last(void* u, int32_t* st, int* sp) { ARGS(3); int n = (int)strlen(lastmsg); wr((uint32_t)a[1], lastmsg, (size_t)n + 1); RET(n); }
static int bfind(const char* n, int make) {
    for (int i = 0; i < nblocks; i++) if (!strcmp(bname[i], n)) return i;
    if (!make || nblocks == 4) return -1; snprintf(bname[nblocks], 32, "%s", n); blocks[nblocks][0] = 0; return nblocks++;
}
static int blen[4];
static int h_dwrite(void* u, int32_t* st, int* sp) {
    ARGS(4); char b[32]; rds((uint32_t)a[1], b, 32); int i = bfind(b, 1); size_t got = 0;
    if (a[3] > 32768) RET(-1);
    nb_program_mem_read(P, (uint32_t)a[2], (uint8_t*)blocks[i], (size_t)a[3], &got); blen[i] = a[3]; RET(a[3]);
}
static int h_dread(void* u, int32_t* st, int* sp) {
    ARGS(4); char b[32]; rds((uint32_t)a[1], b, 32); int i = bfind(b, 0); if (i < 0) RET(-1);
    int n = blen[i] < a[3] ? blen[i] : a[3]; wr((uint32_t)a[2], blocks[i], (size_t)n); RET(n);
}
/* host_call(fn, args, argc, strmask): calc_add adds, echo_len gives a
 * text argument's length, trap_me stops; host_call_ok says which */
static int call_ok = 1;
static int h_call(void* u, int32_t* st, int* sp) {
    ARGS(4); char fn[64]; rds((uint32_t)a[0], fn, 64); int32_t v[8] = { 0 }; int c = a[2] > 8 ? 8 : a[2];
    size_t got = 0; nb_program_mem_read(P, (uint32_t)a[1], (uint8_t*)v, (size_t)c * 4, &got); call_ok = 1;
    if (!strcmp(fn, "calc_add") && c == 2 && a[3] == 0) RET(v[0] + v[1]);
    if (!strcmp(fn, "echo_len") && c == 1 && a[3] == 1) { char t[80]; rds((uint32_t)v[0], t, 80); RET((int)strlen(t)); }
    call_ok = 0; RET(0);
}
static int h_call_ok(void* u, int32_t* st, int* sp) { ARGS(0); (void)a; RET(call_ok); }
static int h_prov(void* u, int32_t* st, int* sp) { ARGS(1); char fn[64]; rds((uint32_t)a[0], fn, 64); RET(!strcmp(fn, "trap_me") || !strcmp(fn, "host_restart_note") ? 1 : 0); }
/* host_restart_note(out, max): the watch port's note after a crash */
static int h_rnote(void* u, int32_t* st, int* sp) {
    ARGS(2); const char* t = "a crash (LoadProhibited). NEos was running: core 0: desktop.desktop_pump > agentdo.agent_run";
    int n = (int)strlen(t); if (n > a[1] - 1) n = a[1] - 1; wr((uint32_t)a[0], t, (size_t)n); wr((uint32_t)a[0] + (uint32_t)n, "", 1); RET(n);
}
static char out[8000];
static const char* run(const char* l) {
    snprintf(line, sizeof line, "%s", l); linen = (int)strlen(line);
    int32_t args[3] = { linen, 60000, 4000 };
    nb_interp_opts o = { 0 }; o.instructions_max = 400000000;
    nb_interp_result r = nb_interp_call(P, "agent_run", args, 3, &o);
    if (r.trapped) { printf("  trap: %s\n", o.trap_msg); fails++; out[0] = 0; return out; }
    int n = r.value; if (n < 0) n = 0; if (n > 4000) n = 4000;
    size_t got = 0; nb_program_mem_read(P, 60000, (uint8_t*)out, (size_t)n, &got); out[n] = 0;
    if (getenv("SHOW")) printf("--- %s\n%s\n", l, out);
    return out;
}
int main(int argc, char** argv) {
    if (argc < 2) return 2;
    FILE* f = fopen(argv[1], "rb"); static char src[1 << 20]; size_t n = fread(src, 1, sizeof src - 1, f); src[n] = 0; fclose(f);
    nb_module* m = nb_parse(src, argv[1]); nb_bytecode* bc = nb_emit_bytecode(m, 1);
    nb_host_binding hb[] = {
        { "api_tool_line", 3, 1, h_tool_line, 0 }, { "host_kmod_count", 0, 1, h_kcount, 0 }, { "host_kmod_name", 3, 1, h_kname, 0 },
        { "host_mod_lines", 1, 1, h_lines, 0 }, { "host_mod_text", 4, 1, h_text, 0 }, { "host_cas10_str", 4, 1, h_cstr, 0 },
        { "host_cas10_put", 3, 0, h_cput, 0 }, { "host_replace_source", 2, 1, h_replace, 0 }, { "host_load_last", 3, 1, h_last, 0 },
        { "host_data_write", 4, 1, h_dwrite, 0 }, { "host_data_read", 4, 1, h_dread, 0 }, { "host_cas9_get", 4, 1, h_cas9, 0 },
        { "host_call", 4, 1, h_call, 0 }, { "host_call_ok", 0, 1, h_call_ok, 0 }, { "host_providers", 1, 1, h_prov, 0 },
        { "host_restart_note", 2, 1, h_rnote, 0 },
    };
    P = nb_program_link(bc, hb, 16);
    if (!P) { printf("link failed\n"); return 1; }
    const nb_meta* meta = nb_module_meta(m); if (meta && meta->memory > 0) nb_program_set_initial_pages(P, meta->memory);
    /* calc: a header, code with a repeated line, a long line, a footer;
     * padded past one host_mod_text read */
    char* p = calc;
    p += sprintf(p, "// cas9: 1\n// name: calc\n// public: calc_tick\n//\nstring HELP \"0-9 + - * /\"\n");
    p += sprintf(p, "string LONG \"%0300d\"\n", 7);
    for (int i = 0; i < 400; i++) p += sprintf(p, "// filler line %03d of the calculator, to pass one read\n", i);
    p += sprintf(p, "  push 1\n  push 1\nexport func calc_tick\nend\n// cas10: 1\n// bg: 16 18 26\n");
    char orig[70000]; strcpy(orig, calc);
    strcpy(other, "// cas9: 1\n// name: notes\n");
    strcpy(fval, "16 18 26");
    printf("the agent's hands (agentdo)\n");
    CHECK(strstr(run("help"), "write NAME") != 0, "help: the lines it takes");
    file_reads = 0;
    CHECK(!strcmp(run("modules"), "settings calc notes "), "modules: every one with text, parked too (not C services)");
    CHECK(file_reads == 0, "modules: no module's file read for the list");
    run("read settings");
    CHECK(strstr(out, "2| // name: settings") && strstr(out, "8| // park: 1") && strstr(out, "lines, all shown]"),
          "read of a parked module: its whole file, read back");
    run("read calc");
    CHECK(!strncmp(out, "1| // cas9: 1\n2| // name: calc\n", 30) && strstr(out, "lines; read calc ") && strstr(out, "6| string LONG \"0000"),
          "read: numbered lines, the long line whole, where to go on");
    run("read calc 400");
    CHECK(!strncmp(out, "400| // filler line 393", 22), "read FROM: from that line");
    run("read calc 405");
    CHECK(strstr(out, "lines, all shown]") && strstr(out, "// bg: 16 18 26"), "read to the end: the footer, all shown");
    CHECK(!strcmp(run("get calc bg"), "16 18 26"), "get: a footer value");
    run("set calc bg 40 40 60");
    CHECK(!strcmp(fval, "40 40 60") && strstr(out, "set: calc bg 40 40 60"), "set: the footer value written");
    run("edit calc\nstring HELP \"0-9 + - * /\"\n=====\nstring HELP \"tap the buttons\"\n");
    CHECK(strstr(out, "done: loaded calc") && strstr(calc, "string HELP \"tap the buttons\"\nstring LONG") && loads == 1 &&
          strlen(calc) == strlen(orig) + 4, "edit: the old text replaced once, the rest kept");
    run("edit calc\nno such text\n=====\nx\n");
    CHECK(strstr(out, "not in the module") && loads == 1, "edit: old text not there, nothing loaded");
    run("edit calc\n  push 1\n=====\n  push 2\n");
    CHECK(strstr(out, "more than once") && loads == 1, "edit: old text twice, nothing loaded");
    run("edit calc\nstring HELP\n");
    CHECK(strstr(out, "no line =====") != 0, "edit: no separator");
    run("undo calc");
    CHECK(strstr(out, "undone: ") && !strcmp(calc, orig), "undo: back to the text before the edit");
    run("undo calc");
    CHECK(strstr(calc, "tap the buttons") != 0, "undo again: the edit back (an undo is undone)");
    /* a whole new text longer than one call carries (> 16 KB): pulled in pieces */
    static char big[40000]; char* q = big;
    q += sprintf(q, "write calc\n// cas9: 1\n// name: calc\n");
    for (int i = 0; i < 600; i++) q += sprintf(q, "// the new calculator, line %03d\n", i);
    pieces = 0;
    run(big);
    CHECK(strstr(out, "done: loaded calc") && !strcmp(calc, strchr(big, '\n') + 1) && pieces >= 5,
          "write: a 20 KB text pulled in pieces, loaded whole");
    run("write calc\n// cas9: 1\n// name: wrong\n");
    CHECK(strstr(out, "not loaded, nothing changed") && strstr(calc, "the new calculator"), "write: the loader refuses, its reason back");
    CHECK(strstr(run("undo notes"), "nothing to undo") != 0, "undo of another module: nothing");
    CHECK(strstr(run("read"), "which module") != 0 && strstr(run("frobnicate x"), "unknown line") != 0, "no name / unknown word");
    CHECK(strstr(run("read nosuch"), "no module of that name") != 0, "read of a module not here");
    CHECK(!strcmp(run("call calc_add 40 -2"), "= 38"), "call: numbers in, the answer back");
    CHECK(!strcmp(run("call echo_len \"hello there\""), "= 11"), "call: a text argument copied in");
    CHECK(strstr(run("call nofn 1"), "no such function") != 0, "call: no such function");
    CHECK(strstr(run("call trap_me"), "stopped") != 0, "call: a call that stopped");
    CHECK(strstr(run("help"), "call FN ARGS") != 0, "help: names call");
    CHECK(strstr(run("restart"), "NEos was running: core 0: desktop.desktop_pump > agentdo.agent_run") != 0,
          "restart: the port's note, whole");
    CHECK(strstr(run("help"), "restart") != 0, "help: names restart");
    printf("%s\n", fails ? "SOME CHECKS FAILED" : "agentdo: all checks pass");
    return fails != 0;
}
