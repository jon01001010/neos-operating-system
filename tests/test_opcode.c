/* test_opcode.c — the Opcode compiler is an NB module
 * (modules/genesis/genesis_opcode.nb). This loads it the way the kernel
 * does, feeds it sample Opcode programs, and checks for each one that
 *   - the NB text it produces parses and compiles in strict mode,
 *   - running that NB does what the Opcode program says (host calls are
 *     recorded and compared with the expected list),
 * and that programs with mistakes are refused with the right message.
 *
 * Usage: opcodetest modules/genesis/genesis_opcode.nb
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"
#include "nb_validate.h"

#define SRC_MAX 16384
#ifndef OUT_MAX
#define OUT_MAX 65536
#endif

/* ─── The compiler module ────────────────────────────────────────── */

static nb_program* g_oc;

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

/* Parse, compile (strict) and link NB text; honours `// memory: N`. */
static nb_program* load_nb(const char* text, const char* name,
                           const nb_host_binding* hosts, int n_hosts,
                           const char** why) {
    nb_module* m = nb_parse(text, name);
    if (!m) { *why = "parse failed"; return NULL; }
    if (nb_module_error_count(m)) {
        static char msg[200];
        snprintf(msg, sizeof(msg), "parse error line %d: %s",
                 nb_module_error(m, 0)->line, nb_module_error(m, 0)->message);
        *why = msg;
        nb_free(m);
        return NULL;
    }
    /* the checker, as the shell runs it before loading (host functions
     * known without extern lines) */
    nb_validation* val = nb_validate_known(m, hosts, n_hosts);
    for (int i = 0; val && i < nb_validation_count(val); i++) {
        const nb_issue* is = nb_validation_issue(val, i);
        if (is->sev != NB_SEV_ERROR) continue;
        static char msg[300];
        snprintf(msg, sizeof(msg), "refused by the checker: %s:%d: %s",
                 is->func ? is->func : "", is->line, is->message);
        *why = msg;
        nb_validation_free(val);
        nb_free(m);
        return NULL;
    }
    nb_validation_free(val);
    nb_bytecode* bc = nb_emit_bytecode(m, 1);
    if (!bc) { *why = "does not compile in strict mode"; nb_free(m); return NULL; }
    nb_program* p = nb_program_link(bc, hosts, n_hosts);
    const nb_meta* meta = nb_module_meta(m);
    if (p) nb_program_set_initial_pages(p, meta && meta->memory > 0 ? meta->memory : 1);
    else *why = "does not link";
    nb_bytecode_free(bc);
    nb_free(m);
    return p;
}

static int g_oc_insns;   /* instructions the last call took */
static int g_compile_insns;  /* ...and the last oc_compile */

static int32_t oc_call(const char* fn, const int32_t* args, int n, int* trapped) {
    nb_interp_opts o;
    memset(&o, 0, sizeof(o));
    o.instructions_max = 50000000;   /* the kernel's per-call budget */
    nb_interp_result r = nb_interp_call(g_oc, fn, args, n, &o);
    g_oc_insns = r.insn_count;
    if (r.trapped) fprintf(stderr, "  opcode.%s trapped: %s\n", fn, o.trap_msg);
    if (trapped) *trapped = r.trapped;
    return r.value;
}

/* Compile Opcode source through the module, exactly as the shell does:
 * copy the source in, call oc_compile, copy the NB text (or the error
 * message) out. Returns the NB length, or a negative number. */
static int oc_compile(const char* src, char* out, char* err, size_t err_max) {
    int trapped = 0;
    size_t len = strlen(src), got = 0;
    out[0] = 0; err[0] = 0;
    int32_t in = oc_call("oc_input", NULL, 0, &trapped);
    if (trapped || len > SRC_MAX ||
        nb_program_mem_write(g_oc, (uint32_t)in, (const uint8_t*)src, len) != 0) {
        snprintf(err, err_max, "cannot hand over the source");
        return -9;
    }
    int32_t args[2] = { in, (int32_t)len };
    int32_t n = oc_call("oc_compile", args, 2, &trapped);
    g_compile_insns = g_oc_insns;
    if (trapped) { snprintf(err, err_max, "compiler trapped"); return -9; }
    if (n < 0 || n >= OUT_MAX) {
        int32_t ea = oc_call("oc_errmsg", NULL, 0, NULL);
        nb_program_mem_read(g_oc, (uint32_t)ea, (uint8_t*)err, err_max - 1, &got);
        err[err_max - 1] = 0;
        return n < 0 ? n : -9;
    }
    int32_t oa = oc_call("oc_output", NULL, 0, NULL);
    if (nb_program_mem_read(g_oc, (uint32_t)oa, (uint8_t*)out, (size_t)n, &got) != 0 ||
        got != (size_t)n) {
        snprintf(err, err_max, "cannot read the NB text");
        return -9;
    }
    out[n] = 0;
    return n;
}

/* ─── Host calls of the compiled programs: recorded, not performed ─── */

/* str: the last argument is the address of a NUL-terminated string in
 * the program's memory; it is recorded as text. */
typedef struct { const char* name; int n; int ret; int32_t value; int str; } host_def;

static const host_def HOSTS[] = {
    { "host_draw_clear",  3, 0, 0 },
    { "host_draw_fill",   3, 0, 0 },
    { "host_draw_stroke_color", 3, 0, 0 },
    { "host_draw_hsl",    3, 0, 0 },
    { "host_draw_rect",   4, 0, 0 },
    { "host_draw_line",   4, 0, 0 },
    { "host_draw_circle", 3, 0, 0 },
    { "host_draw_tri",    6, 0, 0 },
    { "host_draw_poly",   5, 0, 0 },
    { "host_draw_pixel",  2, 0, 0 },
    { "host_draw_pixels", 6, 0, 0 },
    { "host_draw_rects",  2, 0, 0 },
    { "host_draw_width",  0, 1, 320 },
    { "host_draw_height", 0, 1, 240 },
    { "host_draw_alpha",  1, 0, 0 },
    { "host_draw_stroke", 1, 0, 0 },
    { "host_draw_str",    3, 0, 0, 1 },
    { "host_print_str",   1, 0, 0, 1 },
    { "host_printnum",    1, 0, 0 },
    { "host_time_ms",     0, 1, 1000 },
    { "host_pointer",     1, 1, 0 },
    { "host_key_held",    1, 1, 0 },
    { "host_audio_beep",  2, 0, 0 },
    { "host_audio_tone",  3, 0, 0 },
    { "arr_get",          2, 1, 7 },
    { "arr_set",          3, 0, 0 },
    { "clock_daysec",     0, 1, 45296 },
    { "clock_day",        0, 1, 20787 },
};
#define N_HOSTS ((int)(sizeof(HOSTS) / sizeof(HOSTS[0])))

static char g_log[65536];
static nb_program* g_run;     /* the program being run */
static int g_run_max = 1000000;   /* instructions a call of it may take */

/* host_draw_rects(addr, n): "rects n", then each record of the
 * program's memory as "rect x y w h r g b" (a line of its own), so the
 * rects drawn and their colours read as they would be drawn. */
static void record_rects(int32_t addr, int32_t n) {
    size_t at = strlen(g_log);
    at += (size_t)snprintf(g_log + at, sizeof(g_log) - at, "rects %d\n", n);
    for (int i = 0; i < n && i < 4096 && at < sizeof(g_log); i++) {
        int32_t v[5] = {0};
        size_t got = 0;
        nb_program_mem_read(g_run, (uint32_t)(addr + i * 20), (uint8_t*)v, sizeof v, &got);
        at += (size_t)snprintf(g_log + at, sizeof(g_log) - at, "rect %d %d %d %d %d %d %d\n",
                               v[0], v[1], v[2], v[3],
                               (v[4] >> 16) & 255, (v[4] >> 8) & 255, v[4] & 255);
    }
}

static int host_record(void* user, int32_t* stack, int* sp) {
    const host_def* h = (const host_def*)user;
    if (!strcmp(h->name, "host_draw_rects")) {
        record_rects(stack[*sp - 2], stack[*sp - 1]);
        *sp -= 2;
        return 0;
    }
    size_t at = strlen(g_log);
    const char* nm = h->name;
    if (!strncmp(nm, "host_draw_", 10)) nm += 10;
    else if (!strncmp(nm, "host_", 5)) nm += 5;
    at += (size_t)snprintf(g_log + at, sizeof(g_log) - at, "%s", nm);
    for (int i = 0; i < h->n && at < sizeof(g_log); i++) {
        int32_t v = stack[*sp - h->n + i];
        if (h->str && i == h->n - 1) {
            char text[64] = "";
            size_t got = 0;
            nb_program_mem_read(g_run, (uint32_t)v, (uint8_t*)text, sizeof(text) - 1, &got);
            text[sizeof(text) - 1] = 0;
            at += (size_t)snprintf(g_log + at, sizeof(g_log) - at, " \"%s\"", text);
        } else {
            at += (size_t)snprintf(g_log + at, sizeof(g_log) - at, " %d", v);
        }
    }
    if (at < sizeof(g_log)) snprintf(g_log + at, sizeof(g_log) - at, "\n");
    *sp -= h->n;
    if (h->ret) stack[(*sp)++] = h->value;
    return 0;
}

/* Load the NB text of a compiled program and call _globals_init and
 * then each function named in `calls` (separated by spaces; fn:1:2
 * calls fn with the arguments 1 and 2). What the program asked of the
 * host is left in g_log. */
static const char* run_nb(const char* nb, const char* calls) {
    static nb_host_binding hb[N_HOSTS];
    const char* why = "";
    for (int i = 0; i < N_HOSTS; i++) {
        hb[i].name = HOSTS[i].name;
        hb[i].n_params = HOSTS[i].n;
        hb[i].returns = HOSTS[i].ret;
        hb[i].fn = host_record;
        hb[i].user = (void*)&HOSTS[i];
    }
    g_log[0] = 0;
    nb_program* p = load_nb(nb, "user", hb, N_HOSTS, &why);
    if (!p) return why;
    g_run = p;
    char list[256];
    if (strstr(calls, "__globals_init")) snprintf(list, sizeof(list), "%s", calls);
    else snprintf(list, sizeof(list), "_globals_init %s", calls);
    for (char* fn = strtok(list, " "); fn; fn = strtok(NULL, " ")) {
        nb_interp_opts o;
        memset(&o, 0, sizeof(o));
        o.instructions_max = g_run_max;
        int32_t args[4];
        int n = 0;
        for (char* c = strchr(fn, ':'); c && n < 4; c = strchr(c + 1, ':')) {
            *c = 0;
            args[n++] = (int32_t)atoi(c + 1);
        }
        nb_interp_result r = nb_interp_call(p, fn, args, n, &o);
        if (r.trapped) {
            static char msg[300];
            snprintf(msg, sizeof(msg), "%s trapped: %s", fn, o.trap_msg);
            nb_program_free(p);
            return msg;
        }
    }
    nb_program_free(p);
    return NULL;
}

/* ─── The sample programs ────────────────────────────────────────── */

typedef struct {
    const char* what;
    const char* src;      /* Opcode source */
    const char* calls;    /* functions to call after _globals_init */
    const char* expect;   /* host calls expected, one per line */
    const char* error;    /* or: the compile error expected */
} sample;

static const sample SAMPLES[] = {
    { "variables and arithmetic",
      "let a = 2 + 3 * 4\n"
      "let b = (2 + 3) * 4\n"
      "let c = b / 3 - a\n"
      "fn show,\n"
      "  host_printnum a\n"
      "  host_printnum b\n"
      "  host_printnum c\n"
      "  host_printnum 100 - 10 - 1\n"
      "  host_printnum 2 * (3 + 4) * 5\n"
      ".\n",
      "show",
      /* every value is an f32: c is 20 / 3 - 14 = -7.33, cut toward
       * zero on its way to host_printnum (an i32) */
      "printnum 14\nprintnum 20\nprintnum -7\nprintnum 89\nprintnum 70\n", NULL },

    { "assignment, and a variable declared after its use",
      "fn bump,\n"
      "  count = count + step\n"
      "  host_printnum count\n"
      ".\n"
      "let count = 10\n"
      "let step = 5\n",
      "bump bump bump",
      "printnum 15\nprintnum 20\nprintnum 25\n", NULL },

    { "if and else",
      "let n = 0\n"
      "fn tick,\n"
      "  if n < 2,\n"
      "    fill 0 255 0\n"
      "  .\n"
      "  else,\n"
      "    fill 255 0 0\n"
      "  .\n"
      "  if n == 1, host_printnum 111 .\n"
      "  n = n + 1\n"
      ".\n",
      "tick tick tick",
      /* in a tick, fill only notes the colour: it is sent before
       * something is drawn in it, and nothing is */
      "printnum 111\n", NULL },

    { "every comparison",
      "let a = 3\n"
      "let b = 5\n"
      "fn cmp,\n"
      "  host_printnum (a < b)\n"
      "  host_printnum (a > b)\n"
      "  host_printnum (a == b)\n"
      "  host_printnum (a != b)\n"
      "  host_printnum (a <= 3)\n"
      "  host_printnum (a >= 4)\n"
      ".\n",
      "cmp",
      "printnum 1\nprintnum 0\nprintnum 0\nprintnum 1\nprintnum 1\nprintnum 0\n", NULL },

    { "loop (while a condition holds)",
      "let i = 0\n"
      "let sum = 0\n"
      "fn run,\n"
      "  i = 1\n"
      "  sum = 0\n"
      "  loop i <= 10,\n"
      "    sum = sum + i\n"
      "    i = i + 1\n"
      "  .\n"
      "  host_printnum sum\n"
      "  while i > 8, i = i - 1 .\n"
      "  host_printnum i\n"
      ".\n",
      "run",
      "printnum 55\nprintnum 8\n", NULL },

    { "for loop drawing a row of boxes",
      "let size = 10\n"
      "fn tick,\n"
      "  fill 0 0 255\n"
      "  for k 0 to 4,\n"
      "    rect k * 20 5 size size\n"
      "  .\n"
      "  host_printnum k\n"
      ".\n",
      "tick",
      /* the rects of a tick go to the system together, with their
       * colour, before its next call */
      "rects 4\nrect 0 5 10 10 0 0 255\nrect 20 5 10 10 0 0 255\n"
      "rect 40 5 10 10 0 0 255\nrect 60 5 10 10 0 0 255\nprintnum 4\n", NULL },

    { "nested blocks",
      "fn grid,\n"
      "  for y 0 to 3,\n"
      "    for x 0 to 3,\n"
      "      if x == y,\n"
      "        pixel x y\n"
      "      .\n"
      "      else,\n"
      "        if x > y, nop . else, host_printnum x * 10 + y .\n"
      "      .\n"
      "    .\n"
      "  .\n"
      ".\n",
      "grid",
      "pixel 0 0\nprintnum 1\npixel 1 1\nprintnum 2\nprintnum 12\npixel 2 2\n", NULL },

    { "every drawing word",
      "fn tick,\n"
      "  clear 1 2 3\n"
      "  fill 4 5 6\n"
      "  hsl 7 8 9\n"
      "  rect 10 11 12 13\n"
      "  line 14 15 16 17\n"
      "  circle 18 19 20\n"
      "  pixel 21 22\n"
      "  rect 0 0 width height\n"
      "  circle width / 2 height / 2 width - height\n"
      ".\n",
      "tick",
      /* hsl is turned into r g b here (the CSS formula), so that it
       * colours lines too; fill 4 5 6 is never drawn with, and after
       * the rects the fill colour is the last one's already */
      "clear 1 2 3\nrects 1\nrect 10 11 12 13 25 22 21\n"
      "stroke_color 25 22 21\nline 14 15 16 17\n"
      "circle 18 19 20\npixel 21 22\nwidth\nheight\nrects 1\nrect 0 0 320 240 25 22 21\n"
      "width\nheight\nwidth\nheight\ncircle 160 120 80\n", NULL },

    { "several functions, and calls to known functions",
      "let t = 0\n"
      "fn first,\n"
      "  t = host_time_ms + 1\n"
      "  host_printnum t\n"
      "  host_draw_alpha 128\n"
      "  host_time_ms\n"
      ".\n"
      "fn second,\n"
      "  arr_set 1 2 3\n"
      "  t = arr_get(4 5) * 2\n"
      "  host_printnum t + arr_get(1 + 1 t)\n"
      ".\n",
      "second first",
      "arr_set 1 2 3\narr_get 4 5\narr_get 2 14\nprintnum 21\n"
      "time_ms\nprintnum 1001\nalpha 128\ntime_ms\n", NULL },

    { "comments, semicolons, blank lines, func and export",
      "// a comment on its own line\n"
      "\n"
      "let a = 1; let b = 2   // and one after code\n"
      "\n"
      "export fn one, host_printnum a; host_printnum b .\n"
      "func two,\n"
      "\n"
      "  host_printnum a + b ;;\n"
      ".\n",
      "one two",
      "printnum 1\nprintnum 2\nprintnum 3\n", NULL },

    { "a program with no functions",
      "let a = 1\n", "", "", NULL },

    { "an empty program", "", "", "", NULL },


    /* The language of the Opcode IDE (opcode-5): every value an f32. */
    { "numbers: decimals, %, comparisons, and or not",
      "let a = 7 / 2\n"
      "let b = -1\n"
      "let c = 0.25 + .5\n"
      "fn show,\n"
      "  host_printnum a * 10\n"
      "  host_printnum b\n"
      "  host_printnum c * 100\n"
      "  host_printnum 7 % 3\n"
      "  host_printnum -7 % 3\n"
      "  host_printnum (1 < 2) + (2 == 2) + (3 != 3)\n"
      "  host_printnum not 0\n"
      "  host_printnum 3 and 1\n"
      "  host_printnum 2 or 0\n"
      "  a += 1; a *= 2\n"
      "  host_printnum a\n"
      ".\n",
      "show",
      "printnum 35\nprintnum -1\nprintnum 75\nprintnum 1\nprintnum 2\nprintnum 2\n"
      "printnum 1\nprintnum 1\nprintnum 2\nprintnum 9\n", NULL },

    { "functions: parameters, return, locals, recursion",
      "func add a b,\n"
      "  return a + b\n"
      ".\n"
      "func fact n,\n"
      "  if n <= 1, return 1 .\n"
      "  return n * fact n - 1\n"
      ".\n"
      "func tick,\n"
      "  let x = add 2 3\n"
      "  let y = fact 5\n"
      "  host_printnum x\n"
      "  host_printnum y\n"
      "  host_printnum add x y\n"
      ".\n",
      "tick",
      "printnum 5\nprintnum 120\nprintnum 125\n", NULL },

    { "arrays: array get set len push pop data",
      "array a 3\n"
      "func tick,\n"
      "  set a 0 = 10\n"
      "  set a 1 = 20\n"
      "  set a 20 = 99\n"
      "  host_printnum get a 0 + get a 1\n"
      "  host_printnum get a 20\n"
      "  host_printnum len a\n"
      "  push a 7\n"
      "  host_printnum len a\n"
      "  host_printnum pop a\n"
      "  data a 1 2 3\n"
      "  host_printnum get a 2\n"
      "  array b 2\n"
      "  data b \"hi\"\n"
      "  host_printnum get b 1\n"
      "  host_printnum strlen b\n"
      ".\n",
      "tick",
      "printnum 30\nprintnum 0\nprintnum 3\nprintnum 4\nprintnum 7\nprintnum 3\n"
      "printnum 105\nprintnum 2\n", NULL },

    { "structs: new, fields, put, of, free",
      "struct pt x y\n"
      "func tick,\n"
      "  let p = new pt 3 4\n"
      "  p.x += 10\n"
      "  put p y = p.y * 2\n"
      "  host_printnum p.x\n"
      "  host_printnum of p y\n"
      "  let q = new pt\n"
      "  host_printnum q.x\n"
      "  free p\n"
      "  let r = new pt\n"
      "  host_printnum r.y\n"
      ".\n",
      "tick",
      "printnum 13\nprintnum 8\nprintnum 0\nprintnum 0\n", NULL },

    { "elif, switch, break, step, pick",
      "func tick,\n"
      "  for i 0 to 10 step 3,\n"
      "    host_printnum i\n"
      "  .\n"
      "  let n = 0\n"
      "  loop 1,\n"
      "    n += 1\n"
      "    if n > 4, break .\n"
      "  .\n"
      "  host_printnum n\n"
      "  for k 1 to 4,\n"
      "    if k == 1, host_printnum 100 . elif k == 2, host_printnum 200 . else, host_printnum 300 .\n"
      "  .\n"
      "  switch n,\n"
      "    case 4, host_printnum 4 .\n"
      "    case 5, host_printnum 5 .\n"
      "    else, host_printnum 0 .\n"
      "  .\n"
      "  host_printnum pick n > 3 1 2\n"
      ".\n",
      "tick",
      "printnum 0\nprintnum 3\nprintnum 6\nprintnum 9\nprintnum 5\n"
      "printnum 100\nprintnum 200\nprintnum 300\nprintnum 5\nprintnum 1\n", NULL },

    { "math words",
      "func tick,\n"
      "  host_printnum sin 0 * 1000\n"
      "  host_printnum round (sin (PI / 2) * 1000)\n"
      "  host_printnum round (cos PI * 1000)\n"
      "  host_printnum sqrt 16\n"
      "  host_printnum floor -2.5\n"
      "  host_printnum round 2.5\n"
      "  host_printnum abs -3\n"
      "  host_printnum min 3 7 + max 3 7\n"
      "  host_printnum pow 2 10\n"
      "  host_printnum round (pow 2 0.5 * 1000)\n"
      "  host_printnum round (atan2 1 1 * 1000)\n"
      "  host_printnum round (log 100 * 1000)\n"
      "  host_printnum band 12 10 + bor 1 2 + bshl 1 4\n"
      ".\n",
      "tick",
      "printnum 0\nprintnum 1000\nprintnum -1000\nprintnum 4\nprintnum -3\nprintnum 3\n"
      "printnum 3\nprintnum 10\nprintnum 1024\nprintnum 1414\nprintnum 785\nprintnum 4605\n"
      "printnum 27\n", NULL },

    { "text: print, printnum, drawnum, text, drawstr",
      "func tick,\n"
      "  print \"hi\"\n"
      "  print 33\n"
      "  printnum 2.5\n"
      "  drawnum 10 20 (0 - 3.25)\n"
      "  text 5 30 65 66\n"
      "  drawstr 0 50 \"ok\"\n"
      ".\n",
      "tick",
      "print_str \"hi\"\nprint_str \"!\"\nprint_str \"2.5\"\nstr 10 12 \"-3.25\"\n"
      "str 5 22 \"A\"\nstr 15 22 \"B\"\nstr 0 42 \"ok\"\n", NULL },

    { "the sketch the IDE starts with",
      "// name: sketch\n"
      "let t = 0\n"
      "func tick,\n"
      "  t = t + 1\n"
      "  if t > 300, t = 0 .\n"
      "  clear 6 6 16\n"
      "  fill 255 107 43\n"
      "  circle 60 + t 120 40\n"
      ".\n",
      "tick tick",
      /* each tick sends its fill again: others draw between ticks */
      "clear 6 6 16\nfill 255 107 43\ncircle 61 120 40\n"
      "clear 6 6 16\nfill 255 107 43\ncircle 62 120 40\n", NULL },

    { "input words; tick first reads the clock and the mouse",
      "func tick,\n"
      "  host_printnum key\n"
      "  host_printnum down 37\n"
      "  host_printnum click + mousex\n"
      ".\n",
      "tick",
      "time_ms\npointer 2\npointer 0\npointer 1\nprintnum 0\nkey_held 37\nprintnum 0\n"
      "pointer 0\nprintnum 0\n", NULL },

    { "width and height: the window's, once set_size has said",
      "func tick,\n"
      "  host_printnum width\n"
      "  host_printnum height / 2\n"
      ".\n",
      "tick set_size:200:100 tick",
      "width\nprintnum 320\nheight\nprintnum 120\nprintnum 200\nprintnum 50\n", NULL },

    { "render: run once, its pixels drawn every tick",
      "let WIDTH = 2\n"
      "let HEIGHT = 1\n"
      "func render,\n"
      "  pixel 0 = 255\n"
      "  pixel 7 = 300\n"
      ".\n",
      "tick tick",
      "pixels 4096 2 1 0 0 1\npixels 4096 2 1 0 0 1\n", NULL },

    { "shapes, colours and the camera",
      "func tick,\n"
      "  rgba 1 2 3 0.5\n"
      "  alpha 1\n"
      "  camera 10 20\n"
      "  rect 10 20 5 5\n"
      "  tri 10 20 11 21 12 22\n"
      "  oval 10 20 3 4\n"
      "  camera 0 0\n"
      "  stroke 2\n"
      "  line 0 0 3 4\n"
      ".\n",
      "tick",
      "alpha 127\nalpha 255\nrects 1\nrect 0 0 5 5 1 2 3\n"
      "tri 0 0 1 1 2 2\npoly 0 0 3 4 24\nstroke 2\nstroke_color 1 2 3\nline 0 0 3 4\n", NULL },

    /* Fewer calls of the system (in a tick; outside one, every word
     * calls it as it did): */
    { "a fill of the colour sent last is not sent again",
      "fn tick,\n"
      "  fill 1 2 3\n"
      "  circle 1 1 1\n"
      "  fill 1 2 3\n"
      "  fill 1 2 3\n"
      "  circle 2 2 2\n"
      "  fill 4 5 6\n"
      "  fill 1 2 259\n"
      "  circle 3 3 3\n"
      ".\n",
      "tick tick",
      /* 259 is 3 to the system too (a byte); each tick starts afresh */
      "fill 1 2 3\ncircle 1 1 1\ncircle 2 2 2\ncircle 3 3 3\n"
      "fill 1 2 3\ncircle 1 1 1\ncircle 2 2 2\ncircle 3 3 3\n", NULL },

    { "the line colour is sent only before a line",
      "fn tick,\n"
      "  fill 1 2 3\n"
      "  circle 1 1 1\n"
      "  line 0 0 1 1\n"
      "  fill 1 2 3\n"
      "  line 0 0 2 2\n"
      "  fill 4 5 6\n"
      "  circle 2 2 2\n"
      "  tri 0 0 1 1 2 0\n"
      "  line 0 0 3 3\n"
      ".\n",
      "tick",
      "fill 1 2 3\ncircle 1 1 1\nstroke_color 1 2 3\nline 0 0 1 1\nline 0 0 2 2\n"
      "fill 4 5 6\ncircle 2 2 2\ntri 0 0 1 1 2 0\nstroke_color 4 5 6\nline 0 0 3 3\n", NULL },

    { "time: the clock is read once a tick",
      "let s = 0\n"
      "fn tick,\n"
      "  for i 0 to 5, s = s + time .\n"
      "  host_printnum s\n"
      "  host_printnum dt * 1000\n"
      ".\n"
      "fn f,\n"
      "  host_printnum time + time\n"
      ".\n",
      "tick tick f",
      /* _globals_init reads it for time's start; outside a tick (f)
       * every time reads it */
      "time_ms\ntime_ms\npointer 2\npointer 0\npointer 1\nprintnum 0\nprintnum 16\n"
      "time_ms\npointer 2\npointer 0\npointer 1\nprintnum 0\nprintnum 0\n"
      "time_ms\ntime_ms\nprintnum 0\n", NULL },

    { "rects: one call, in order with text, lines and alpha",
      "fn tick,\n"
      "  fill 255 0 0\n"
      "  rect 1 1 2 2\n"
      "  rect 3 3 2 2\n"
      "  drawstr 0 20 \"a\"\n"
      "  fill 0 255 0\n"
      "  rect 5 5 2 2\n"
      "  line 0 0 1 1\n"
      "  alpha 0.5\n"
      "  rect 7 7 2 2\n"
      "  alpha 1\n"
      "  rect 9 9 2 2\n"
      "  if 1, return .\n"
      "  rect 0 0 1 1\n"
      ".\n",
      "tick",
      "rects 2\nrect 1 1 2 2 255 0 0\nrect 3 3 2 2 255 0 0\nstr 0 12 \"a\"\n"
      "rects 1\nrect 5 5 2 2 0 255 0\nstroke_color 0 255 0\nline 0 0 1 1\n"
      "alpha 127\nrects 1\nrect 7 7 2 2 0 255 0\nalpha 255\n"
      "rects 1\nrect 9 9 2 2 0 255 0\n", NULL },

    { "rects: 512 at most in one call",
      "fn tick,\n"
      "  fill 9 9 9\n"
      "  for i 0 to 600, rect i 0 1 1 .\n"
      ".\n",
      "tick",
      "rects 512\n"
      "rect 0 0 1 1 9 9 9\n"
      "rect 1 0 1 1 9 9 9\n"
      "rect 2 0 1 1 9 9 9\n"
      "rect 3 0 1 1 9 9 9\n"
      "rect 4 0 1 1 9 9 9\n"
      "rect 5 0 1 1 9 9 9\n"
      "rect 6 0 1 1 9 9 9\n"
      "rect 7 0 1 1 9 9 9\n"
      "rect 8 0 1 1 9 9 9\n"
      "rect 9 0 1 1 9 9 9\n"
      "rect 10 0 1 1 9 9 9\n"
      "rect 11 0 1 1 9 9 9\n"
      "rect 12 0 1 1 9 9 9\n"
      "rect 13 0 1 1 9 9 9\n"
      "rect 14 0 1 1 9 9 9\n"
      "rect 15 0 1 1 9 9 9\n"
      "rect 16 0 1 1 9 9 9\n"
      "rect 17 0 1 1 9 9 9\n"
      "rect 18 0 1 1 9 9 9\n"
      "rect 19 0 1 1 9 9 9\n"
      "rect 20 0 1 1 9 9 9\n"
      "rect 21 0 1 1 9 9 9\n"
      "rect 22 0 1 1 9 9 9\n"
      "rect 23 0 1 1 9 9 9\n"
      "rect 24 0 1 1 9 9 9\n"
      "rect 25 0 1 1 9 9 9\n"
      "rect 26 0 1 1 9 9 9\n"
      "rect 27 0 1 1 9 9 9\n"
      "rect 28 0 1 1 9 9 9\n"
      "rect 29 0 1 1 9 9 9\n"
      "rect 30 0 1 1 9 9 9\n"
      "rect 31 0 1 1 9 9 9\n"
      "rect 32 0 1 1 9 9 9\n"
      "rect 33 0 1 1 9 9 9\n"
      "rect 34 0 1 1 9 9 9\n"
      "rect 35 0 1 1 9 9 9\n"
      "rect 36 0 1 1 9 9 9\n"
      "rect 37 0 1 1 9 9 9\n"
      "rect 38 0 1 1 9 9 9\n"
      "rect 39 0 1 1 9 9 9\n"
      "rect 40 0 1 1 9 9 9\n"
      "rect 41 0 1 1 9 9 9\n"
      "rect 42 0 1 1 9 9 9\n"
      "rect 43 0 1 1 9 9 9\n"
      "rect 44 0 1 1 9 9 9\n"
      "rect 45 0 1 1 9 9 9\n"
      "rect 46 0 1 1 9 9 9\n"
      "rect 47 0 1 1 9 9 9\n"
      "rect 48 0 1 1 9 9 9\n"
      "rect 49 0 1 1 9 9 9\n"
      "rect 50 0 1 1 9 9 9\n"
      "rect 51 0 1 1 9 9 9\n"
      "rect 52 0 1 1 9 9 9\n"
      "rect 53 0 1 1 9 9 9\n"
      "rect 54 0 1 1 9 9 9\n"
      "rect 55 0 1 1 9 9 9\n"
      "rect 56 0 1 1 9 9 9\n"
      "rect 57 0 1 1 9 9 9\n"
      "rect 58 0 1 1 9 9 9\n"
      "rect 59 0 1 1 9 9 9\n"
      "rect 60 0 1 1 9 9 9\n"
      "rect 61 0 1 1 9 9 9\n"
      "rect 62 0 1 1 9 9 9\n"
      "rect 63 0 1 1 9 9 9\n"
      "rect 64 0 1 1 9 9 9\n"
      "rect 65 0 1 1 9 9 9\n"
      "rect 66 0 1 1 9 9 9\n"
      "rect 67 0 1 1 9 9 9\n"
      "rect 68 0 1 1 9 9 9\n"
      "rect 69 0 1 1 9 9 9\n"
      "rect 70 0 1 1 9 9 9\n"
      "rect 71 0 1 1 9 9 9\n"
      "rect 72 0 1 1 9 9 9\n"
      "rect 73 0 1 1 9 9 9\n"
      "rect 74 0 1 1 9 9 9\n"
      "rect 75 0 1 1 9 9 9\n"
      "rect 76 0 1 1 9 9 9\n"
      "rect 77 0 1 1 9 9 9\n"
      "rect 78 0 1 1 9 9 9\n"
      "rect 79 0 1 1 9 9 9\n"
      "rect 80 0 1 1 9 9 9\n"
      "rect 81 0 1 1 9 9 9\n"
      "rect 82 0 1 1 9 9 9\n"
      "rect 83 0 1 1 9 9 9\n"
      "rect 84 0 1 1 9 9 9\n"
      "rect 85 0 1 1 9 9 9\n"
      "rect 86 0 1 1 9 9 9\n"
      "rect 87 0 1 1 9 9 9\n"
      "rect 88 0 1 1 9 9 9\n"
      "rect 89 0 1 1 9 9 9\n"
      "rect 90 0 1 1 9 9 9\n"
      "rect 91 0 1 1 9 9 9\n"
      "rect 92 0 1 1 9 9 9\n"
      "rect 93 0 1 1 9 9 9\n"
      "rect 94 0 1 1 9 9 9\n"
      "rect 95 0 1 1 9 9 9\n"
      "rect 96 0 1 1 9 9 9\n"
      "rect 97 0 1 1 9 9 9\n"
      "rect 98 0 1 1 9 9 9\n"
      "rect 99 0 1 1 9 9 9\n"
      "rect 100 0 1 1 9 9 9\n"
      "rect 101 0 1 1 9 9 9\n"
      "rect 102 0 1 1 9 9 9\n"
      "rect 103 0 1 1 9 9 9\n"
      "rect 104 0 1 1 9 9 9\n"
      "rect 105 0 1 1 9 9 9\n"
      "rect 106 0 1 1 9 9 9\n"
      "rect 107 0 1 1 9 9 9\n"
      "rect 108 0 1 1 9 9 9\n"
      "rect 109 0 1 1 9 9 9\n"
      "rect 110 0 1 1 9 9 9\n"
      "rect 111 0 1 1 9 9 9\n"
      "rect 112 0 1 1 9 9 9\n"
      "rect 113 0 1 1 9 9 9\n"
      "rect 114 0 1 1 9 9 9\n"
      "rect 115 0 1 1 9 9 9\n"
      "rect 116 0 1 1 9 9 9\n"
      "rect 117 0 1 1 9 9 9\n"
      "rect 118 0 1 1 9 9 9\n"
      "rect 119 0 1 1 9 9 9\n"
      "rect 120 0 1 1 9 9 9\n"
      "rect 121 0 1 1 9 9 9\n"
      "rect 122 0 1 1 9 9 9\n"
      "rect 123 0 1 1 9 9 9\n"
      "rect 124 0 1 1 9 9 9\n"
      "rect 125 0 1 1 9 9 9\n"
      "rect 126 0 1 1 9 9 9\n"
      "rect 127 0 1 1 9 9 9\n"
      "rect 128 0 1 1 9 9 9\n"
      "rect 129 0 1 1 9 9 9\n"
      "rect 130 0 1 1 9 9 9\n"
      "rect 131 0 1 1 9 9 9\n"
      "rect 132 0 1 1 9 9 9\n"
      "rect 133 0 1 1 9 9 9\n"
      "rect 134 0 1 1 9 9 9\n"
      "rect 135 0 1 1 9 9 9\n"
      "rect 136 0 1 1 9 9 9\n"
      "rect 137 0 1 1 9 9 9\n"
      "rect 138 0 1 1 9 9 9\n"
      "rect 139 0 1 1 9 9 9\n"
      "rect 140 0 1 1 9 9 9\n"
      "rect 141 0 1 1 9 9 9\n"
      "rect 142 0 1 1 9 9 9\n"
      "rect 143 0 1 1 9 9 9\n"
      "rect 144 0 1 1 9 9 9\n"
      "rect 145 0 1 1 9 9 9\n"
      "rect 146 0 1 1 9 9 9\n"
      "rect 147 0 1 1 9 9 9\n"
      "rect 148 0 1 1 9 9 9\n"
      "rect 149 0 1 1 9 9 9\n"
      "rect 150 0 1 1 9 9 9\n"
      "rect 151 0 1 1 9 9 9\n"
      "rect 152 0 1 1 9 9 9\n"
      "rect 153 0 1 1 9 9 9\n"
      "rect 154 0 1 1 9 9 9\n"
      "rect 155 0 1 1 9 9 9\n"
      "rect 156 0 1 1 9 9 9\n"
      "rect 157 0 1 1 9 9 9\n"
      "rect 158 0 1 1 9 9 9\n"
      "rect 159 0 1 1 9 9 9\n"
      "rect 160 0 1 1 9 9 9\n"
      "rect 161 0 1 1 9 9 9\n"
      "rect 162 0 1 1 9 9 9\n"
      "rect 163 0 1 1 9 9 9\n"
      "rect 164 0 1 1 9 9 9\n"
      "rect 165 0 1 1 9 9 9\n"
      "rect 166 0 1 1 9 9 9\n"
      "rect 167 0 1 1 9 9 9\n"
      "rect 168 0 1 1 9 9 9\n"
      "rect 169 0 1 1 9 9 9\n"
      "rect 170 0 1 1 9 9 9\n"
      "rect 171 0 1 1 9 9 9\n"
      "rect 172 0 1 1 9 9 9\n"
      "rect 173 0 1 1 9 9 9\n"
      "rect 174 0 1 1 9 9 9\n"
      "rect 175 0 1 1 9 9 9\n"
      "rect 176 0 1 1 9 9 9\n"
      "rect 177 0 1 1 9 9 9\n"
      "rect 178 0 1 1 9 9 9\n"
      "rect 179 0 1 1 9 9 9\n"
      "rect 180 0 1 1 9 9 9\n"
      "rect 181 0 1 1 9 9 9\n"
      "rect 182 0 1 1 9 9 9\n"
      "rect 183 0 1 1 9 9 9\n"
      "rect 184 0 1 1 9 9 9\n"
      "rect 185 0 1 1 9 9 9\n"
      "rect 186 0 1 1 9 9 9\n"
      "rect 187 0 1 1 9 9 9\n"
      "rect 188 0 1 1 9 9 9\n"
      "rect 189 0 1 1 9 9 9\n"
      "rect 190 0 1 1 9 9 9\n"
      "rect 191 0 1 1 9 9 9\n"
      "rect 192 0 1 1 9 9 9\n"
      "rect 193 0 1 1 9 9 9\n"
      "rect 194 0 1 1 9 9 9\n"
      "rect 195 0 1 1 9 9 9\n"
      "rect 196 0 1 1 9 9 9\n"
      "rect 197 0 1 1 9 9 9\n"
      "rect 198 0 1 1 9 9 9\n"
      "rect 199 0 1 1 9 9 9\n"
      "rect 200 0 1 1 9 9 9\n"
      "rect 201 0 1 1 9 9 9\n"
      "rect 202 0 1 1 9 9 9\n"
      "rect 203 0 1 1 9 9 9\n"
      "rect 204 0 1 1 9 9 9\n"
      "rect 205 0 1 1 9 9 9\n"
      "rect 206 0 1 1 9 9 9\n"
      "rect 207 0 1 1 9 9 9\n"
      "rect 208 0 1 1 9 9 9\n"
      "rect 209 0 1 1 9 9 9\n"
      "rect 210 0 1 1 9 9 9\n"
      "rect 211 0 1 1 9 9 9\n"
      "rect 212 0 1 1 9 9 9\n"
      "rect 213 0 1 1 9 9 9\n"
      "rect 214 0 1 1 9 9 9\n"
      "rect 215 0 1 1 9 9 9\n"
      "rect 216 0 1 1 9 9 9\n"
      "rect 217 0 1 1 9 9 9\n"
      "rect 218 0 1 1 9 9 9\n"
      "rect 219 0 1 1 9 9 9\n"
      "rect 220 0 1 1 9 9 9\n"
      "rect 221 0 1 1 9 9 9\n"
      "rect 222 0 1 1 9 9 9\n"
      "rect 223 0 1 1 9 9 9\n"
      "rect 224 0 1 1 9 9 9\n"
      "rect 225 0 1 1 9 9 9\n"
      "rect 226 0 1 1 9 9 9\n"
      "rect 227 0 1 1 9 9 9\n"
      "rect 228 0 1 1 9 9 9\n"
      "rect 229 0 1 1 9 9 9\n"
      "rect 230 0 1 1 9 9 9\n"
      "rect 231 0 1 1 9 9 9\n"
      "rect 232 0 1 1 9 9 9\n"
      "rect 233 0 1 1 9 9 9\n"
      "rect 234 0 1 1 9 9 9\n"
      "rect 235 0 1 1 9 9 9\n"
      "rect 236 0 1 1 9 9 9\n"
      "rect 237 0 1 1 9 9 9\n"
      "rect 238 0 1 1 9 9 9\n"
      "rect 239 0 1 1 9 9 9\n"
      "rect 240 0 1 1 9 9 9\n"
      "rect 241 0 1 1 9 9 9\n"
      "rect 242 0 1 1 9 9 9\n"
      "rect 243 0 1 1 9 9 9\n"
      "rect 244 0 1 1 9 9 9\n"
      "rect 245 0 1 1 9 9 9\n"
      "rect 246 0 1 1 9 9 9\n"
      "rect 247 0 1 1 9 9 9\n"
      "rect 248 0 1 1 9 9 9\n"
      "rect 249 0 1 1 9 9 9\n"
      "rect 250 0 1 1 9 9 9\n"
      "rect 251 0 1 1 9 9 9\n"
      "rect 252 0 1 1 9 9 9\n"
      "rect 253 0 1 1 9 9 9\n"
      "rect 254 0 1 1 9 9 9\n"
      "rect 255 0 1 1 9 9 9\n"
      "rect 256 0 1 1 9 9 9\n"
      "rect 257 0 1 1 9 9 9\n"
      "rect 258 0 1 1 9 9 9\n"
      "rect 259 0 1 1 9 9 9\n"
      "rect 260 0 1 1 9 9 9\n"
      "rect 261 0 1 1 9 9 9\n"
      "rect 262 0 1 1 9 9 9\n"
      "rect 263 0 1 1 9 9 9\n"
      "rect 264 0 1 1 9 9 9\n"
      "rect 265 0 1 1 9 9 9\n"
      "rect 266 0 1 1 9 9 9\n"
      "rect 267 0 1 1 9 9 9\n"
      "rect 268 0 1 1 9 9 9\n"
      "rect 269 0 1 1 9 9 9\n"
      "rect 270 0 1 1 9 9 9\n"
      "rect 271 0 1 1 9 9 9\n"
      "rect 272 0 1 1 9 9 9\n"
      "rect 273 0 1 1 9 9 9\n"
      "rect 274 0 1 1 9 9 9\n"
      "rect 275 0 1 1 9 9 9\n"
      "rect 276 0 1 1 9 9 9\n"
      "rect 277 0 1 1 9 9 9\n"
      "rect 278 0 1 1 9 9 9\n"
      "rect 279 0 1 1 9 9 9\n"
      "rect 280 0 1 1 9 9 9\n"
      "rect 281 0 1 1 9 9 9\n"
      "rect 282 0 1 1 9 9 9\n"
      "rect 283 0 1 1 9 9 9\n"
      "rect 284 0 1 1 9 9 9\n"
      "rect 285 0 1 1 9 9 9\n"
      "rect 286 0 1 1 9 9 9\n"
      "rect 287 0 1 1 9 9 9\n"
      "rect 288 0 1 1 9 9 9\n"
      "rect 289 0 1 1 9 9 9\n"
      "rect 290 0 1 1 9 9 9\n"
      "rect 291 0 1 1 9 9 9\n"
      "rect 292 0 1 1 9 9 9\n"
      "rect 293 0 1 1 9 9 9\n"
      "rect 294 0 1 1 9 9 9\n"
      "rect 295 0 1 1 9 9 9\n"
      "rect 296 0 1 1 9 9 9\n"
      "rect 297 0 1 1 9 9 9\n"
      "rect 298 0 1 1 9 9 9\n"
      "rect 299 0 1 1 9 9 9\n"
      "rect 300 0 1 1 9 9 9\n"
      "rect 301 0 1 1 9 9 9\n"
      "rect 302 0 1 1 9 9 9\n"
      "rect 303 0 1 1 9 9 9\n"
      "rect 304 0 1 1 9 9 9\n"
      "rect 305 0 1 1 9 9 9\n"
      "rect 306 0 1 1 9 9 9\n"
      "rect 307 0 1 1 9 9 9\n"
      "rect 308 0 1 1 9 9 9\n"
      "rect 309 0 1 1 9 9 9\n"
      "rect 310 0 1 1 9 9 9\n"
      "rect 311 0 1 1 9 9 9\n"
      "rect 312 0 1 1 9 9 9\n"
      "rect 313 0 1 1 9 9 9\n"
      "rect 314 0 1 1 9 9 9\n"
      "rect 315 0 1 1 9 9 9\n"
      "rect 316 0 1 1 9 9 9\n"
      "rect 317 0 1 1 9 9 9\n"
      "rect 318 0 1 1 9 9 9\n"
      "rect 319 0 1 1 9 9 9\n"
      "rect 320 0 1 1 9 9 9\n"
      "rect 321 0 1 1 9 9 9\n"
      "rect 322 0 1 1 9 9 9\n"
      "rect 323 0 1 1 9 9 9\n"
      "rect 324 0 1 1 9 9 9\n"
      "rect 325 0 1 1 9 9 9\n"
      "rect 326 0 1 1 9 9 9\n"
      "rect 327 0 1 1 9 9 9\n"
      "rect 328 0 1 1 9 9 9\n"
      "rect 329 0 1 1 9 9 9\n"
      "rect 330 0 1 1 9 9 9\n"
      "rect 331 0 1 1 9 9 9\n"
      "rect 332 0 1 1 9 9 9\n"
      "rect 333 0 1 1 9 9 9\n"
      "rect 334 0 1 1 9 9 9\n"
      "rect 335 0 1 1 9 9 9\n"
      "rect 336 0 1 1 9 9 9\n"
      "rect 337 0 1 1 9 9 9\n"
      "rect 338 0 1 1 9 9 9\n"
      "rect 339 0 1 1 9 9 9\n"
      "rect 340 0 1 1 9 9 9\n"
      "rect 341 0 1 1 9 9 9\n"
      "rect 342 0 1 1 9 9 9\n"
      "rect 343 0 1 1 9 9 9\n"
      "rect 344 0 1 1 9 9 9\n"
      "rect 345 0 1 1 9 9 9\n"
      "rect 346 0 1 1 9 9 9\n"
      "rect 347 0 1 1 9 9 9\n"
      "rect 348 0 1 1 9 9 9\n"
      "rect 349 0 1 1 9 9 9\n"
      "rect 350 0 1 1 9 9 9\n"
      "rect 351 0 1 1 9 9 9\n"
      "rect 352 0 1 1 9 9 9\n"
      "rect 353 0 1 1 9 9 9\n"
      "rect 354 0 1 1 9 9 9\n"
      "rect 355 0 1 1 9 9 9\n"
      "rect 356 0 1 1 9 9 9\n"
      "rect 357 0 1 1 9 9 9\n"
      "rect 358 0 1 1 9 9 9\n"
      "rect 359 0 1 1 9 9 9\n"
      "rect 360 0 1 1 9 9 9\n"
      "rect 361 0 1 1 9 9 9\n"
      "rect 362 0 1 1 9 9 9\n"
      "rect 363 0 1 1 9 9 9\n"
      "rect 364 0 1 1 9 9 9\n"
      "rect 365 0 1 1 9 9 9\n"
      "rect 366 0 1 1 9 9 9\n"
      "rect 367 0 1 1 9 9 9\n"
      "rect 368 0 1 1 9 9 9\n"
      "rect 369 0 1 1 9 9 9\n"
      "rect 370 0 1 1 9 9 9\n"
      "rect 371 0 1 1 9 9 9\n"
      "rect 372 0 1 1 9 9 9\n"
      "rect 373 0 1 1 9 9 9\n"
      "rect 374 0 1 1 9 9 9\n"
      "rect 375 0 1 1 9 9 9\n"
      "rect 376 0 1 1 9 9 9\n"
      "rect 377 0 1 1 9 9 9\n"
      "rect 378 0 1 1 9 9 9\n"
      "rect 379 0 1 1 9 9 9\n"
      "rect 380 0 1 1 9 9 9\n"
      "rect 381 0 1 1 9 9 9\n"
      "rect 382 0 1 1 9 9 9\n"
      "rect 383 0 1 1 9 9 9\n"
      "rect 384 0 1 1 9 9 9\n"
      "rect 385 0 1 1 9 9 9\n"
      "rect 386 0 1 1 9 9 9\n"
      "rect 387 0 1 1 9 9 9\n"
      "rect 388 0 1 1 9 9 9\n"
      "rect 389 0 1 1 9 9 9\n"
      "rect 390 0 1 1 9 9 9\n"
      "rect 391 0 1 1 9 9 9\n"
      "rect 392 0 1 1 9 9 9\n"
      "rect 393 0 1 1 9 9 9\n"
      "rect 394 0 1 1 9 9 9\n"
      "rect 395 0 1 1 9 9 9\n"
      "rect 396 0 1 1 9 9 9\n"
      "rect 397 0 1 1 9 9 9\n"
      "rect 398 0 1 1 9 9 9\n"
      "rect 399 0 1 1 9 9 9\n"
      "rect 400 0 1 1 9 9 9\n"
      "rect 401 0 1 1 9 9 9\n"
      "rect 402 0 1 1 9 9 9\n"
      "rect 403 0 1 1 9 9 9\n"
      "rect 404 0 1 1 9 9 9\n"
      "rect 405 0 1 1 9 9 9\n"
      "rect 406 0 1 1 9 9 9\n"
      "rect 407 0 1 1 9 9 9\n"
      "rect 408 0 1 1 9 9 9\n"
      "rect 409 0 1 1 9 9 9\n"
      "rect 410 0 1 1 9 9 9\n"
      "rect 411 0 1 1 9 9 9\n"
      "rect 412 0 1 1 9 9 9\n"
      "rect 413 0 1 1 9 9 9\n"
      "rect 414 0 1 1 9 9 9\n"
      "rect 415 0 1 1 9 9 9\n"
      "rect 416 0 1 1 9 9 9\n"
      "rect 417 0 1 1 9 9 9\n"
      "rect 418 0 1 1 9 9 9\n"
      "rect 419 0 1 1 9 9 9\n"
      "rect 420 0 1 1 9 9 9\n"
      "rect 421 0 1 1 9 9 9\n"
      "rect 422 0 1 1 9 9 9\n"
      "rect 423 0 1 1 9 9 9\n"
      "rect 424 0 1 1 9 9 9\n"
      "rect 425 0 1 1 9 9 9\n"
      "rect 426 0 1 1 9 9 9\n"
      "rect 427 0 1 1 9 9 9\n"
      "rect 428 0 1 1 9 9 9\n"
      "rect 429 0 1 1 9 9 9\n"
      "rect 430 0 1 1 9 9 9\n"
      "rect 431 0 1 1 9 9 9\n"
      "rect 432 0 1 1 9 9 9\n"
      "rect 433 0 1 1 9 9 9\n"
      "rect 434 0 1 1 9 9 9\n"
      "rect 435 0 1 1 9 9 9\n"
      "rect 436 0 1 1 9 9 9\n"
      "rect 437 0 1 1 9 9 9\n"
      "rect 438 0 1 1 9 9 9\n"
      "rect 439 0 1 1 9 9 9\n"
      "rect 440 0 1 1 9 9 9\n"
      "rect 441 0 1 1 9 9 9\n"
      "rect 442 0 1 1 9 9 9\n"
      "rect 443 0 1 1 9 9 9\n"
      "rect 444 0 1 1 9 9 9\n"
      "rect 445 0 1 1 9 9 9\n"
      "rect 446 0 1 1 9 9 9\n"
      "rect 447 0 1 1 9 9 9\n"
      "rect 448 0 1 1 9 9 9\n"
      "rect 449 0 1 1 9 9 9\n"
      "rect 450 0 1 1 9 9 9\n"
      "rect 451 0 1 1 9 9 9\n"
      "rect 452 0 1 1 9 9 9\n"
      "rect 453 0 1 1 9 9 9\n"
      "rect 454 0 1 1 9 9 9\n"
      "rect 455 0 1 1 9 9 9\n"
      "rect 456 0 1 1 9 9 9\n"
      "rect 457 0 1 1 9 9 9\n"
      "rect 458 0 1 1 9 9 9\n"
      "rect 459 0 1 1 9 9 9\n"
      "rect 460 0 1 1 9 9 9\n"
      "rect 461 0 1 1 9 9 9\n"
      "rect 462 0 1 1 9 9 9\n"
      "rect 463 0 1 1 9 9 9\n"
      "rect 464 0 1 1 9 9 9\n"
      "rect 465 0 1 1 9 9 9\n"
      "rect 466 0 1 1 9 9 9\n"
      "rect 467 0 1 1 9 9 9\n"
      "rect 468 0 1 1 9 9 9\n"
      "rect 469 0 1 1 9 9 9\n"
      "rect 470 0 1 1 9 9 9\n"
      "rect 471 0 1 1 9 9 9\n"
      "rect 472 0 1 1 9 9 9\n"
      "rect 473 0 1 1 9 9 9\n"
      "rect 474 0 1 1 9 9 9\n"
      "rect 475 0 1 1 9 9 9\n"
      "rect 476 0 1 1 9 9 9\n"
      "rect 477 0 1 1 9 9 9\n"
      "rect 478 0 1 1 9 9 9\n"
      "rect 479 0 1 1 9 9 9\n"
      "rect 480 0 1 1 9 9 9\n"
      "rect 481 0 1 1 9 9 9\n"
      "rect 482 0 1 1 9 9 9\n"
      "rect 483 0 1 1 9 9 9\n"
      "rect 484 0 1 1 9 9 9\n"
      "rect 485 0 1 1 9 9 9\n"
      "rect 486 0 1 1 9 9 9\n"
      "rect 487 0 1 1 9 9 9\n"
      "rect 488 0 1 1 9 9 9\n"
      "rect 489 0 1 1 9 9 9\n"
      "rect 490 0 1 1 9 9 9\n"
      "rect 491 0 1 1 9 9 9\n"
      "rect 492 0 1 1 9 9 9\n"
      "rect 493 0 1 1 9 9 9\n"
      "rect 494 0 1 1 9 9 9\n"
      "rect 495 0 1 1 9 9 9\n"
      "rect 496 0 1 1 9 9 9\n"
      "rect 497 0 1 1 9 9 9\n"
      "rect 498 0 1 1 9 9 9\n"
      "rect 499 0 1 1 9 9 9\n"
      "rect 500 0 1 1 9 9 9\n"
      "rect 501 0 1 1 9 9 9\n"
      "rect 502 0 1 1 9 9 9\n"
      "rect 503 0 1 1 9 9 9\n"
      "rect 504 0 1 1 9 9 9\n"
      "rect 505 0 1 1 9 9 9\n"
      "rect 506 0 1 1 9 9 9\n"
      "rect 507 0 1 1 9 9 9\n"
      "rect 508 0 1 1 9 9 9\n"
      "rect 509 0 1 1 9 9 9\n"
      "rect 510 0 1 1 9 9 9\n"
      "rect 511 0 1 1 9 9 9\n"
      "rects 88\n"
      "rect 512 0 1 1 9 9 9\n"
      "rect 513 0 1 1 9 9 9\n"
      "rect 514 0 1 1 9 9 9\n"
      "rect 515 0 1 1 9 9 9\n"
      "rect 516 0 1 1 9 9 9\n"
      "rect 517 0 1 1 9 9 9\n"
      "rect 518 0 1 1 9 9 9\n"
      "rect 519 0 1 1 9 9 9\n"
      "rect 520 0 1 1 9 9 9\n"
      "rect 521 0 1 1 9 9 9\n"
      "rect 522 0 1 1 9 9 9\n"
      "rect 523 0 1 1 9 9 9\n"
      "rect 524 0 1 1 9 9 9\n"
      "rect 525 0 1 1 9 9 9\n"
      "rect 526 0 1 1 9 9 9\n"
      "rect 527 0 1 1 9 9 9\n"
      "rect 528 0 1 1 9 9 9\n"
      "rect 529 0 1 1 9 9 9\n"
      "rect 530 0 1 1 9 9 9\n"
      "rect 531 0 1 1 9 9 9\n"
      "rect 532 0 1 1 9 9 9\n"
      "rect 533 0 1 1 9 9 9\n"
      "rect 534 0 1 1 9 9 9\n"
      "rect 535 0 1 1 9 9 9\n"
      "rect 536 0 1 1 9 9 9\n"
      "rect 537 0 1 1 9 9 9\n"
      "rect 538 0 1 1 9 9 9\n"
      "rect 539 0 1 1 9 9 9\n"
      "rect 540 0 1 1 9 9 9\n"
      "rect 541 0 1 1 9 9 9\n"
      "rect 542 0 1 1 9 9 9\n"
      "rect 543 0 1 1 9 9 9\n"
      "rect 544 0 1 1 9 9 9\n"
      "rect 545 0 1 1 9 9 9\n"
      "rect 546 0 1 1 9 9 9\n"
      "rect 547 0 1 1 9 9 9\n"
      "rect 548 0 1 1 9 9 9\n"
      "rect 549 0 1 1 9 9 9\n"
      "rect 550 0 1 1 9 9 9\n"
      "rect 551 0 1 1 9 9 9\n"
      "rect 552 0 1 1 9 9 9\n"
      "rect 553 0 1 1 9 9 9\n"
      "rect 554 0 1 1 9 9 9\n"
      "rect 555 0 1 1 9 9 9\n"
      "rect 556 0 1 1 9 9 9\n"
      "rect 557 0 1 1 9 9 9\n"
      "rect 558 0 1 1 9 9 9\n"
      "rect 559 0 1 1 9 9 9\n"
      "rect 560 0 1 1 9 9 9\n"
      "rect 561 0 1 1 9 9 9\n"
      "rect 562 0 1 1 9 9 9\n"
      "rect 563 0 1 1 9 9 9\n"
      "rect 564 0 1 1 9 9 9\n"
      "rect 565 0 1 1 9 9 9\n"
      "rect 566 0 1 1 9 9 9\n"
      "rect 567 0 1 1 9 9 9\n"
      "rect 568 0 1 1 9 9 9\n"
      "rect 569 0 1 1 9 9 9\n"
      "rect 570 0 1 1 9 9 9\n"
      "rect 571 0 1 1 9 9 9\n"
      "rect 572 0 1 1 9 9 9\n"
      "rect 573 0 1 1 9 9 9\n"
      "rect 574 0 1 1 9 9 9\n"
      "rect 575 0 1 1 9 9 9\n"
      "rect 576 0 1 1 9 9 9\n"
      "rect 577 0 1 1 9 9 9\n"
      "rect 578 0 1 1 9 9 9\n"
      "rect 579 0 1 1 9 9 9\n"
      "rect 580 0 1 1 9 9 9\n"
      "rect 581 0 1 1 9 9 9\n"
      "rect 582 0 1 1 9 9 9\n"
      "rect 583 0 1 1 9 9 9\n"
      "rect 584 0 1 1 9 9 9\n"
      "rect 585 0 1 1 9 9 9\n"
      "rect 586 0 1 1 9 9 9\n"
      "rect 587 0 1 1 9 9 9\n"
      "rect 588 0 1 1 9 9 9\n"
      "rect 589 0 1 1 9 9 9\n"
      "rect 590 0 1 1 9 9 9\n"
      "rect 591 0 1 1 9 9 9\n"
      "rect 592 0 1 1 9 9 9\n"
      "rect 593 0 1 1 9 9 9\n"
      "rect 594 0 1 1 9 9 9\n"
      "rect 595 0 1 1 9 9 9\n"
      "rect 596 0 1 1 9 9 9\n"
      "rect 597 0 1 1 9 9 9\n"
      "rect 598 0 1 1 9 9 9\n"
      "rect 599 0 1 1 9 9 9\n"
      , NULL },

    { "rects and colours as before outside a tick, or after a system call",
      "fn f,\n"
      "  fill 1 2 3\n"
      "  rect 0 0 1 1\n"
      ".\n"
      "fn tick,\n"
      "  fill 1 2 3\n"
      "  rect 1 1 1 1\n"
      "  host_draw_rect 2 2 1 1\n"
      "  rect 3 3 1 1\n"
      "  arr_set 1 2 3\n"
      "  fill 4 5 6\n"
      "  rect 4 4 1 1\n"
      "  arr_set 1 2 3\n"
      "  rect 5 5 1 1\n"
      ".\n",
      "f tick",
      /* a function of the system that draws gets the colours fill
       * sent before (and may change them: rect 3 3 is drawn at once,
       * in the colour the system has); one that does not draw only has
       * the rects drawn before it */
      "fill 1 2 3\nstroke_color 1 2 3\nrect 0 0 1 1\n"
      "rects 1\nrect 1 1 1 1 1 2 3\nstroke_color 1 2 3\nrect 2 2 1 1\nrect 3 3 1 1\n"
      "arr_set 1 2 3\nrects 1\nrect 4 4 1 1 4 5 6\narr_set 1 2 3\n"
      "rects 1\nrect 5 5 1 1 4 5 6\n", NULL },

    /* Mistakes are refused, with the line they are on. */
    { "error: unknown name",
      "fn tick,\n  rect 0 0 nosuch 5\n.\n", NULL, NULL,
      "L2: unknown identifier" },
    { "error: assignment to an undeclared variable",
      "let a = 1\nfn tick,\n\n  b = 2\n.\n", NULL, NULL,
      "L4: assign to unknown var" },
    { "error: if without a comma",
      "fn tick,\n  if 1 fill 1 2 3 .\n.\n", NULL, NULL,
      "L2: if: expected ','" },
    { "error: missing closing parenthesis",
      "let a = (1 + 2\n", NULL, NULL,
      "L1: expected ')'" },
    { "error: call with arguments inside an expression needs ( )",
      "let a = 1\nfn f,\n  a = arr_get 1 2\n.\n", NULL, NULL,
      "L3: n-arg callable in expression needs (...)" },
    { "error: for without to",
      "fn f,\n  for i 0 5, nop .\n.\n", NULL, NULL,
      "L2: for: expected 'to'" },
    { "error: a 3d word",
      "func init,\n  mode3d\n.\n", NULL, NULL,
      "L2: 3d words are not supported on NEos" },
    { "error: an array that was never made",
      "func f, set q 0 = 1 .\n", NULL, NULL,
      "L1: unknown array" },
    { "error: assignment to a const",
      "const k = 1\nfunc f,\n  k = 2\n.\n", NULL, NULL,
      "L3: cannot reassign const" },
    { "error: break outside a loop",
      "func f,\n  break\n.\n", NULL, NULL,
      "L2: break outside a loop" },
    { "error: function without a name",
      "fn , nop .\n", NULL, NULL,
      "L1: fn: expected name" },
};
#define N_SAMPLES ((int)(sizeof(SAMPLES) / sizeof(SAMPLES[0])))

/* The compiler reads the NB text of its runtime helpers from its own
 * data block `runtime` with host_data_read(module, block, dst, max), as
 * the shell serves it: the `//| ` lines of the block, joined by new
 * lines. */
static char* g_rt_block;
static int g_rt_len;

static void read_block(const char* text, const char* name) {
    char head[64];
    snprintf(head, sizeof head, "// data %s\n", name);
    const char* p = strstr(text, head);
    g_rt_len = 0;
    free(g_rt_block);
    g_rt_block = malloc(strlen(text) + 1);
    if (!p || !g_rt_block) return;
    p += strlen(head);
    while (!strncmp(p, "//|", 3)) {
        const char* l = p + 3;
        if (*l == ' ') l++;
        const char* e = strchr(l, '\n');
        size_t ll = e ? (size_t)(e - l) : strlen(l);
        memcpy(g_rt_block + g_rt_len, l, ll);
        g_rt_len += (int)ll;
        g_rt_block[g_rt_len++] = '\n';
        if (!e) break;
        p = e + 1;
    }
    if (g_rt_len > 0) g_rt_len--;
}

static int host_data_read(void* user, int32_t* stack, int* sp) {
    (void)user;
    int32_t dst = stack[*sp - 2], max = stack[*sp - 1];
    *sp -= 4;
    int n = g_rt_len < max ? g_rt_len : max;
    if (n < 0 || nb_program_mem_write(g_oc, (uint32_t)dst, (const uint8_t*)g_rt_block,
                                      (size_t)n) != 0) n = -1;
    stack[(*sp)++] = n;
    return 0;
}

/* Load the compiler module, with its runtime block. 0 on failure. */
static int load_compiler(const char* path) {
    static nb_host_binding hb[1];
    char* text = slurp(path);
    if (!text) { printf("opcode: cannot read %s\n", path); return 0; }
    read_block(text, "runtime");
    hb[0].name = "host_data_read";
    hb[0].n_params = 4;
    hb[0].returns = 1;
    hb[0].fn = host_data_read;
    hb[0].user = NULL;
    const char* why = "";
    g_oc = load_nb(text, path, hb, 1, &why);
    free(text);
    if (!g_oc) { printf("opcode: %s: %s\n", path, why); return 0; }
    oc_call("oc_init", NULL, 0, NULL);
    return 1;
}


/* ─── --emit / --check: a module shipped compiled ──────────────────
 * A module whose code this compiler makes from its own data block
 * `source`: a watch face (the watch has no time to compile Opcode each
 * time a face opens) and every IDE example (opening one runs it without
 * waking the compiler, which the watch has too little memory for). The
 * code sits between the line EMIT_START and the block `// data source`,
 * and is what the shell's RUN would load: every function of the program
 * with the module's name in front (as prefix_functions in
 * shell/shell_host.c), init run once at the start of the first tick (or
 * at the end of the globals, without a tick). --emit writes it into the
 * file (make shipped); --check fails if the file does not hold what its
 * source compiles to now. Both then run it: the globals, set_size at
 * the watch's size, a few ticks. */
#define EMIT_START "// ==== made by the Opcode compiler from the block `source`: make shipped ====\n"

static int emit_prefix(const char* in, const char* pfx, char* out, size_t max) {
    char fns[64][48];
    int nf = 0;
    for (const char* p = in; (p = strstr(p, "export func ")) != NULL; ) {
        p += 12;
        size_t l = 0;
        while (p[l] && p[l] != ' ' && p[l] != '\n' && p[l] != '\r') l++;
        if (nf < 64 && l < 48) { memcpy(fns[nf], p, l); fns[nf][l] = 0; nf++; }
    }
    size_t o = 0, pl = strlen(pfx);
    const char* p = in;
    while (*p) {
        const char* e = strchr(p, '\n');
        size_t ll = e ? (size_t)(e - p) + 1 : strlen(p);
        const char* at = NULL;
        if (!strncmp(p, "// name:", 8)) { p += ll; continue; }
        if (!strncmp(p, "export func ", 12)) at = p + 12;
        else {
            const char* q = p;
            while (*q == ' ' || *q == '\t') q++;
            if (!strncmp(q, "call ", 5)) {
                const char* n = q + 5;
                size_t l = 0;
                while (n[l] && n[l] != ' ' && n[l] != '\n' && n[l] != '\r') l++;
                for (int i = 0; i < nf; i++)
                    if (strlen(fns[i]) == l && !strncmp(fns[i], n, l)) { at = n; break; }
            }
        }
        size_t need = ll + (at ? pl + 1 : 0);
        if (o + need + 1 > max) return -1;
        if (at) {
            size_t h = (size_t)(at - p);
            memcpy(out + o, p, h); o += h;
            memcpy(out + o, pfx, pl); o += pl;
            out[o++] = '_';
            memcpy(out + o, at, ll - h); o += ll - h;
        } else {
            memcpy(out + o, p, ll); o += ll;
        }
        p += ll;
    }
    out[o] = 0;
    return (int)o;
}

/* init once: at the start of the first tick if there is one, else at
 * the end of the globals (as shell_load_source does) */
static void emit_init_in_tick(char* buf, size_t max, const char* name) {
    char key[96], tk[96], ins[300], gl[100];
    snprintf(key, sizeof key, "export func %s_init\n", name);
    snprintf(tk, sizeof tk, "export func %s_tick\n", name);
    if (!strstr(buf, key)) return;
    char* g = strstr(buf, tk);
    if (!g) {
        snprintf(key, sizeof key, "export func %s__globals_init", name);
        g = strstr(buf, key);
        char* e = g ? strstr(g, "\nend") : NULL;
        int il = snprintf(ins, sizeof ins, "\n  call %s_init", name);
        size_t tot = strlen(buf);
        if (e && tot + (size_t)il + 1 < max) {
            memmove(e + il, e, tot - (size_t)(e - buf) + 1);
            memcpy(e, ins, (size_t)il);
        }
        return;
    }
    char* e = g + strlen(tk);
    while (!strncmp(e, "  param ", 8) || !strncmp(e, "  local ", 8) ||
           !strncmp(e, "param ", 6) || !strncmp(e, "local ", 6)) {
        char* n = strchr(e, '\n');
        if (!n) break;
        e = n + 1;
    }
    int il = snprintf(ins, sizeof ins,
                      "  global_get %s__ran\n  eqz\n  if\n  push 1\n  global_set %s__ran\n"
                      "  call %s_init\n  end\n", name, name, name);
    int gll = snprintf(gl, sizeof gl, "global %s__ran 0\n", name);
    size_t tot = strlen(buf);
    if (tot + (size_t)il + (size_t)gll + 1 >= max) return;
    memmove(e + il, e, tot - (size_t)(e - buf) + 1);
    memcpy(e, ins, (size_t)il);
    char* f = strstr(buf, "export func ");
    tot = strlen(buf);
    memmove(f + gll, f, tot - (size_t)(f - buf) + 1);
    memcpy(f, gl, (size_t)gll);
}

static int read_source_block(const char* file, char* src, size_t max) {
    size_t at = 0;
    const char* p = file ? strstr(file, "// data source\n") : NULL;
    if (p) p = strchr(p, '\n') + 1;
    while (p && !strncmp(p, "//|", 3)) {
        const char* e = strchr(p, '\n');
        size_t l = e ? (size_t)(e - p) : strlen(p);
        const char* t = p + 3;
        if (*t == ' ') t++;
        size_t tl = (size_t)(p + l - t);
        if (at + tl + 2 < max) { memcpy(src + at, t, tl); at += tl; src[at++] = '\n'; }
        p = e ? e + 1 : NULL;
    }
    src[at] = 0;
    return (int)at;
}

static const char* run_nb(const char* nb, const char* calls);

static int emit_module(const char* path, int write) {
    char* file = slurp(path);
    static char src[SRC_MAX + 1], raw[OUT_MAX + 1], code[OUT_MAX * 2];
    char err[200], name[64] = "";
    if (!file) { printf("  shipped %s: cannot read\n", path); return 1; }
    const char* np = strstr(file, "// name:");
    if (np) sscanf(np + 8, " %63s", name);
    char* start = strstr(file, EMIT_START);
    char* end = strstr(file, "// data source\n");
    if (!name[0] || !start || !end || end < start || !read_source_block(file, src, sizeof src)) {
        printf("  shipped %s: needs a name, the line \"%.40s...\" and a block source\n",
               path, EMIT_START);
        free(file);
        return 1;
    }
    start += strlen(EMIT_START);
    if (oc_compile(src, raw, err, sizeof err) < 0) {
        printf("  shipped %s: %s\n", path, err);
        free(file);
        return 1;
    }
    int n = emit_prefix(raw, name, code, sizeof code - 4096);
    if (n < 0) { printf("  shipped %s: too long\n", path); free(file); return 1; }
    emit_init_in_tick(code, sizeof code, name);
    /* an extern line for each function it calls that it does not have
     * (the system's: host_draw_..., clock_daysec), so the module is
     * checked as any other; HOSTS has their signatures */
    {
        static char ex[8192];
        size_t el = 0;
        ex[0] = 0;
        for (const char* p = code; (p = strstr(p, "call ")) != NULL; p += 5) {
            char fn[64], def[80];
            if (sscanf(p + 5, "%63[A-Za-z0-9_]", fn) != 1) continue;
            snprintf(def, sizeof def, "func %s", fn);
            int own = 0;
            for (const char* d = code; !own && (d = strstr(d, def)) != NULL; d++) {
                char after = d[strlen(def)];
                own = (d == code || d[-1] == '\n' || d[-1] == ' ') &&
                      (after == '\n' || after == ' ');
            }
            if (own) continue;
            char line[200];
            int h = 0;
            while (h < N_HOSTS && strcmp(HOSTS[h].name, fn)) h++;
            if (h == N_HOSTS) {
                printf("  shipped %s: calls %s, which the test's HOSTS does not know\n", path, fn);
                free(file);
                return 1;
            }
            int ll = snprintf(line, sizeof line, "// extern %s %s(", HOSTS[h].ret ? "i32" : "void", fn);
            for (int i = 0; i < HOSTS[h].n; i++)
                ll += snprintf(line + ll, sizeof line - (size_t)ll, "%si32", i ? ", " : "");
            snprintf(line + ll, sizeof line - (size_t)ll, ")\n");
            if (!strstr(ex, line) && el + strlen(line) < sizeof ex) {
                strcpy(ex + el, line);
                el += strlen(line);
            }
        }
        size_t tot = strlen(code);
        if (tot + el + 1 < sizeof code) {
            memmove(code + el, code, tot + 1);
            memcpy(code, ex, el);
        }
    }
    size_t cl = strlen(code);
    if (cl && code[cl - 1] != '\n') { code[cl++] = '\n'; code[cl] = 0; }
    code[cl++] = '\n'; code[cl] = 0;
    int same = (size_t)(end - start) == cl && !memcmp(start, code, cl);
    int bad = 0;
    if (write && !same) {
        FILE* f = fopen(path, "wb");
        if (!f) { printf("  shipped %s: cannot write\n", path); free(file); return 1; }
        fwrite(file, 1, (size_t)(start - file), f);
        fwrite(code, 1, cl, f);
        fputs(end, f);
        fclose(f);
    } else if (!write && !same) {
        printf("  shipped %s: not what its source compiles to now (make shipped)\n", path);
        bad = 1;
    }
    /* it runs: the globals, set_size at the watch's size, a few ticks */
    char calls[200], fn[96];
    int cl2 = snprintf(calls, sizeof calls, "%s__globals_init", name);
    snprintf(fn, sizeof fn, "export func %s_set_size\n", name);
    if (strstr(code, fn))
        cl2 += snprintf(calls + cl2, sizeof calls - (size_t)cl2, " %s_set_size:410:430", name);
    snprintf(fn, sizeof fn, "export func %s_tick\n", name);
    if (strstr(code, fn))
        snprintf(calls + cl2, sizeof calls - (size_t)cl2, " %s_tick %s_tick %s_tick", name, name, name);
    const char* why = run_nb(code, calls);
    if (getenv("OPCODE_LOG")) fputs(g_log, stderr);
    if (why) { printf("  shipped %s: %s\n", path, why); bad = 1; }
    printf("  shipped %-50s %s\n", path, bad ? "FAIL" : (write && !same ? "written" : "OK"));
    free(file);
    return bad;
}

#ifndef OPCODE_TEST_NO_MAIN
int main(int argc, char** argv) {
    /* opcodetest --emit|--check COMPILER.nb MODULE.nb... */
    if (argc > 2 && (!strcmp(argv[1], "--emit") || !strcmp(argv[1], "--check"))) {
        if (!load_compiler(argv[2])) return 1;
        int bad = 0;
        g_run_max = 50000000;
        for (int a = 3; a < argc; a++) bad += emit_module(argv[a], argv[1][2] == 'e');
        printf("opcode: %d shipped modules, %d failed\n", argc - 3, bad);
        return bad ? 1 : 0;
    }
    const char* path = argc > 1 ? argv[1] : "modules/genesis/genesis_opcode.nb";
    if (!load_compiler(path)) return 1;

    static char nb[OUT_MAX + 1];
    char err[200];
    int failed = 0;
    for (int i = 0; i < N_SAMPLES; i++) {
        const sample* s = &SAMPLES[i];
        const char* bad = NULL;
        int n = oc_compile(s->src, nb, err, sizeof(err));
        if (s->error) {
            if (n >= 0) bad = "compiled, but an error was expected";
            else if (strcmp(err, s->error)) bad = "wrong error message";
        } else if (n < 0) {
            bad = "does not compile";
        } else {
            bad = run_nb(nb, s->calls);
            if (!bad && strcmp(g_log, s->expect)) bad = "wrong behaviour";
        }
        printf("  %-58s %s\n", s->what, bad ? "FAIL" : "OK");
        if (bad) {
            failed++;
            printf("    %s\n", bad);
            if (n < 0) printf("    compiler said: %s\n", err);
            else if (!s->error)
                printf("    host calls expected:\n%s    host calls made:\n%s",
                       s->expect, g_log);
        }
    }

    /* A program too large for the 64 KB of NB text is refused, not cut.
     * (text x y c c ...: some 40 bytes of NB for each character) */
    {
        static char big[SRC_MAX + 1];
        size_t at = (size_t)snprintf(big, sizeof(big), "fn f,\n");
        while (at + 40 < SRC_MAX)
            at += (size_t)snprintf(big + at, sizeof(big) - at, "text 1 2 3 4 5 6 7 8 9 1 2 3\n");
        snprintf(big + at, sizeof(big) - at, ".\n");
        int n = oc_compile(big, nb, err, sizeof(err));
        int ok = n == -2 && !strcmp(err, "output buffer full");
        printf("  %-58s %s\n", "error: NB text larger than the output buffer",
               ok ? "OK" : "FAIL");
        if (!ok) { failed++; printf("    got %d: %s\n", n, err); }
        /* ...and the compiler works again afterwards. */
        n = oc_compile("fn f, fill 1 2 3 .\n", nb, err, sizeof(err));
        const char* bad = n < 0 ? "does not compile" : run_nb(nb, "f");
        ok = !bad && !strcmp(g_log, "fill 1 2 3\nstroke_color 1 2 3\n");
        printf("  %-58s %s\n", "compiles again after an error", ok ? "OK" : "FAIL");
        if (!ok) failed++;
    }

    /* The IDE's examples (files given after the compiler): each one's
     * `source` block compiled, checked, linked, then init and a few
     * ticks run, as RUN does. */
    int n_ex = 0;
    g_run_max = 50000000;   /* the device's limit per call (nb_runtime.c) */
    for (int a = 2; a < argc; a++) {
        char* file = slurp(argv[a]);
        static char src[SRC_MAX + 1];
        size_t at = 0;
        const char* p = file ? strstr(file, "// data source\n") : NULL;
        if (p) p = strchr(p, '\n') + 1;
        while (p && !strncmp(p, "//|", 3)) {
            const char* e = strchr(p, '\n');
            size_t l = e ? (size_t)(e - p) : strlen(p);
            const char* t = p + 3;
            if (*t == ' ') t++;
            size_t tl = (size_t)(p + l - t);
            if (at + tl + 2 < sizeof src) { memcpy(src + at, t, tl); at += tl; src[at++] = '\n'; }
            p = e ? e + 1 : NULL;
        }
        src[at] = 0;
        const char* bad = NULL;
        if (!file || !at) bad = "no source block";
        else if (oc_compile(src, nb, err, sizeof(err)) < 0) bad = err;
        else {
            char calls[64] = "";
            if (strstr(nb, "func init")) strcat(calls, "init ");
            if (strstr(nb, "func tick")) strcat(calls, "tick tick tick");
            bad = run_nb(nb, calls);
        }
        const char* base = strrchr(argv[a], '/');
        printf("  example %-50s %s\n", base ? base + 1 : argv[a], bad ? "FAIL" : "OK");
        if (bad) { failed++; printf("    %s\n", bad); }
        n_ex++;
        free(file);
    }

    nb_program_free(g_oc);
    printf("opcode: %d programs, %d examples, %d failed\n", N_SAMPLES + 2, n_ex, failed);
    return failed ? 1 : 0;
}
#endif
