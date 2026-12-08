/* pipeline_run.c: a module the pipeline translated (C -> clang wasm32 ->
 * tools/pipeline/wasm2nb_neos.js -> .nb) through NEos's real parser,
 * checker (nb_validate), bytecode and interpreter, each call compared with
 * the same C compiled for this computer (a shared library, dlopen).
 *
 * usage: piperun [--files DIR] [--with OTHER.nb ...] MODULE.nb [NATIVE.so CALLS [WANT]]
 * --files DIR: the folder the card's calls (a translated program's fopen)
 * read from, in place of NEos's card.
 *        piperun [--with OTHER.nb ...] MODULE.nb WANT   (C's answers from a WANT file)
 * --with: another module the translated one calls through the kernel
 * (modules/shell/i64.nb for 64-bit maths): loaded beside it, each of its
 * exported functions answering the module's extern of that name, its
 * arguments passed as the kernel passes them (plain numbers). The
 * instructions run there are counted apart ("in i64.nb").
 * WANT: the calls with C's answers (`kind fn args = bits`), written by the
 * first form; the second form is for QEMU's virt machine, where there is
 * no dlopen, built with -DPIPE_VIRT -DNB_NATIVE_AT_LINK so every function
 * runs as NEos's AArch64 code (Makefile check-native).
 * CALLS: one call a line, `i fn a b ...` (int arguments and result) or
 * `f fn a b ...` (float), `g fn ...` (float arguments, int result), `u fn ...`
 * (int arguments, float result), or `v fn a b ...` (int arguments, no result
 * compared: run for its effect), or `t fn a b ... ~ TEXT` (must trap, TEXT in
 * the trap message: C's undefined behaviour WebAssembly traps on; the
 * native C is not called), or `l fn SIG a b ...`: whole numbers of
 * 64 or 32 bits, doubles and floats mixed, SIG one letter for the result
 * then one an argument (l 64-bit, i 32-bit, d double, f float; result v:
 * none), e.g. `l mul64 lll 3 -4`, `l scale ddi 2.5 3`. A 64-bit argument
 * (l or d) is two NB arguments (low word, high word); a 64-bit result is
 * the low word returned and the high word from the module's
 * <module>__hi(), and is compared whole: a double by its 64 bits, a NaN
 * only as a NaN (any NaN bits; f64.nb gives the default one). A double
 * argument is any text strtod reads (nan, inf, -0, 0x1p63) or `bits:0x...`
 * (its 64 bits; the WANT file writes them so). (The native C is called with every argument in a
 * 64-bit register: right for int and long long arguments, and for an
 * 8-byte struct of two ints, which both ABIs pass in one register.) fn is the C name; the module's function
 * is <module>_fn (its exports carry the module's name). Lines starting
 * with # are skipped. Without NATIVE.so: only parse, check and run the
 * module's init (tools/pipeline/c2nb.sh uses that).
 * Prints parse / checker / run results; exit 0 only if everything
 * parsed, passed the checker with no errors and no warnings, and every
 * call gave C's answer.
 *
 * The module's data blocks (`// data NAME` + `//| ` lines) are read from
 * its text as the shell reads them (shell/shell_host.c data_load), and
 * host_data_read_at answers from them, so the module's init copies the
 * C's data into memory as it does on NEos. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#ifndef PIPE_VIRT
#include <dlfcn.h>
#include <unistd.h>
#endif
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"
#include "nb_validate.h"
#ifdef NB_NATIVE_AT_LINK
#include "nb_native.h"
#endif

static char* slurp(const char* p) {
    FILE* f = fopen(p, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char* s = malloc((size_t)n + 1); if (fread(s, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(s); return NULL; }
    s[n] = 0; fclose(f); return s;
}
static int32_t fb(float f) { int32_t b; memcpy(&b, &f, 4); return b; }
static float bf(int32_t b) { float f; memcpy(&f, &b, 4); return f; }

/* ─── data blocks, as the shell reads them ─────────────────────────── */
typedef struct { char name[24]; char* text; int len; } block;
/* a module: the one tested, or one loaded beside it (--with); each has its
 * own blocks, which its own host_data_read_at answers from */
typedef struct { char name[64]; nb_program* p; block blk[256]; int nblk; int reads; } modctx;
static modctx g_main;
#define g_blk g_main.blk
#define g_nblk g_main.nblk
#define g_modname g_main.name
#define g_prog g_main.p
#define g_reads g_main.reads

static void blocks_load(modctx* M, const char* src) {
    const char* p = src;
    while ((p = strstr(p, "// data ")) != NULL && M->nblk < 256) {
        if (p != src && p[-1] != '\n') { p += 8; continue; }
        const char* nm = p + 8;
        const char* eol = strchr(nm, '\n');
        size_t nl = eol ? (size_t)(eol - nm) : strlen(nm);
        while (nl > 0 && (nm[nl-1] == ' ' || nm[nl-1] == '\r')) nl--;
        if (nl == 0 || nl >= 24 || !eol || memchr(nm, ' ', nl)) { p = nm; continue; }
        block* b = &M->blk[M->nblk++];
        memcpy(b->name, nm, nl); b->name[nl] = 0;
        size_t cap = 1024; b->text = malloc(cap); b->len = 0;
        const char* q = eol + 1;
        while (!strncmp(q, "//|", 3)) {
            const char* l = q + 3;
            if (*l == ' ') l++;
            const char* e = strchr(l, '\n');
            size_t ll = e ? (size_t)(e - l) : strlen(l);
            while (b->len + ll + 2 > cap) { cap *= 2; b->text = realloc(b->text, cap); }
            memcpy(b->text + b->len, l, ll); b->len += (int)ll;
            b->text[b->len++] = '\n';
            if (!e) break;
            q = e + 1;
        }
        if (b->len > 0) b->len--;          /* no newline after the last line */
        p = q;
    }
}
static int mem_str_in(nb_program* P, uint32_t a, char* out, int max) {
    for (int i = 0; i < max; i++) {
        uint8_t c;
        size_t got = 0; if (nb_program_mem_read(P, a + (uint32_t)i, &c, 1, &got) != 0 || got != 1) return -1;
        out[i] = (char)c;
        if (!c) return 0;
    }
    return -1;
}
static int mem_str(uint32_t a, char* out, int max) { return mem_str_in(g_prog, a, out, max); }
/* host_data_read_at(mod, blk, off, dst, n) -> bytes copied, -1 if no block;
 * u: the calling module (NULL: the one tested) */
static int nb_host_data_read_at(void* u, int32_t* st, int* sp) {
    modctx* M = u ? u : &g_main;
    int32_t* a = st + *sp - 5;
    char mod[64], name[24];
    int32_t rv = -1;
    M->reads++;
    if (mem_str_in(M->p, (uint32_t)a[0], mod, sizeof mod) == 0 && mem_str_in(M->p, (uint32_t)a[1], name, sizeof name) == 0 &&
        !strcmp(mod, M->name) && a[2] >= 0 && a[4] >= 0) {
        for (int i = 0; i < M->nblk; i++) {
            if (strcmp(M->blk[i].name, name)) continue;
            int off = a[2], n = a[4];
            if (off > M->blk[i].len) off = M->blk[i].len;
            if (n > M->blk[i].len - off) n = M->blk[i].len - off;
            rv = nb_program_mem_write(M->p, (uint32_t)a[3], (const uint8_t*)M->blk[i].text + off, (size_t)n) == 0 ? n : 0;
            break;
        }
    }
    *sp -= 5;
    st[(*sp)++] = rv;
    return 0;
}

/* an imported function the C may call (p11): the module gets it as a host
 * binding, the native library from this program (built with -rdynamic) */
int host_twice(int x) { return 2 * x + 1; }
static int nb_host_twice(void* u, int32_t* st, int* sp) { (void)u; st[*sp - 1] = host_twice(st[*sp - 1]); return 0; }
/* p11's host_apply takes a C function pointer, which the translation
 * refuses (the caller becomes a stub that traps): natively it calls it,
 * in NB it is never reached */
int host_apply(int (*f)(int), int x) { return f(x); }
static int nb_host_apply(void* u, int32_t* st, int* sp) { (void)u; (void)st; *sp -= 1; return 1; }
/* term_print(text, n): the terminal's line (a translated program's
 * stdout, tools/pipeline/libc/src/neos/neos_stdio.c). Declared `buf`: the
 * kernel copies the n bytes from the caller; here they are read from the
 * module tested. Each line is kept (with its '\n') for the `o` calls. */
static char g_out[65536];
static int g_outn;
static int nb_term_print(void* u, int32_t* st, int* sp) {
    (void)u;
    int32_t a = st[*sp - 2], n = st[*sp - 1];
    *sp -= 2;
    if (n < 0 || n > 4096) return 1;
    for (int i = 0; i < n && g_outn < (int)sizeof g_out - 2; i++) {
        uint8_t c; size_t got = 0;
        if (nb_program_mem_read(g_prog, (uint32_t)(a + i), &c, 1, &got) != 0 || got != 1) return 1;
        g_out[g_outn++] = (char)c;
    }
    g_out[g_outn++] = '\n';
    g_out[g_outn] = 0;
    return 0;
}
/* the card's read-only calls (shell/shell_host.c, the SD inspector's),
 * which a translated program's fopen reads through
 * (tools/pipeline/libc/src/neos/neos_file.c): answered from the folder
 * given with --files (a stand-in for the card; any names, not only 8.3)
 *   host_card_read(dir, name, off, out, max) -> bytes, -1 no file
 *   host_card_list(dir, i, out, max) -> "f NAME SIZE" / "d NAME", -1 */
static const char* g_files = ".";
static int card_path(const char* dir, const char* name, char* out, size_t room) {
    if (strstr(dir, "..") || strstr(name, "..") || strchr(name, '/')) return -1;
    snprintf(out, room, "%s/%s%s%s", g_files, dir, *dir ? "/" : "", name);
    return 0;
}
static int nb_host_card_read(void* u, int32_t* st, int* sp) {
    (void)u;
    int32_t* a = st + *sp - 5;
    char dir[64], name[64], path[512];
    static uint8_t buf[4096];
    int32_t rv = -1;
    if (mem_str((uint32_t)a[0], dir, sizeof dir) == 0 && mem_str((uint32_t)a[1], name, sizeof name) == 0 &&
        a[2] >= 0 && a[4] > 0 && card_path(dir, name, path, sizeof path) == 0) {
        FILE* f = fopen(path, "rb");
        if (f) {
            int n = a[4] > 4096 ? 4096 : a[4];
            size_t got = 0;
            if (fseek(f, a[2], SEEK_SET) == 0) got = fread(buf, 1, (size_t)n, f);
            fclose(f);
            rv = (got == 0 || nb_program_mem_write(g_prog, (uint32_t)a[3], buf, got) == 0) ? (int32_t)got : -1;
        }
    }
    *sp -= 5;
    st[(*sp)++] = rv;
    return 0;
}
#ifndef PIPE_VIRT
#include <dirent.h>
#include <sys/stat.h>
static int cmp_str(const void* x, const void* y) { return strcmp(*(char* const*)x, *(char* const*)y); }
#endif
static int nb_host_card_list(void* u, int32_t* st, int* sp) {
    (void)u;
    int32_t* a = st + *sp - 4;
    int32_t rv = -1;
#ifndef PIPE_VIRT
    char dir[64], path[512], line[300];
    if (mem_str((uint32_t)a[0], dir, sizeof dir) == 0 && a[1] >= 0 && a[3] > 0 && !strstr(dir, "..")) {
        snprintf(path, sizeof path, "%s/%s", g_files, dir);
        DIR* d = opendir(path);
        char* names[1024]; int n = 0;
        struct dirent* e;
        while (d && (e = readdir(d)) != NULL && n < 1024) if (e->d_name[0] != '.') names[n++] = strdup(e->d_name);
        if (d) closedir(d);
        qsort(names, (size_t)n, sizeof names[0], cmp_str);
        if (a[1] < n) {
            char full[1024]; struct stat sb;
            snprintf(full, sizeof full, "%s/%s", path, names[a[1]]);
            if (stat(full, &sb) == 0 && S_ISDIR(sb.st_mode)) snprintf(line, sizeof line, "d %s", names[a[1]]);
            else snprintf(line, sizeof line, "f %s %lld", names[a[1]], (long long)sb.st_size);
            int len = (int)strlen(line);
            if (len >= a[3]) len = a[3] - 1;
            line[len] = 0;
            if (nb_program_mem_write(g_prog, (uint32_t)a[2], (const uint8_t*)line, (size_t)len + 1) == 0) rv = len;
        }
        for (int i = 0; i < n; i++) free(names[i]);
    }
#endif
    *sp -= 4;
    st[(*sp)++] = rv;
    return 0;
}
/* the time of day (tools/pipeline/libc/src/neos/time.c, C's time()):
 * host_providers("host_time_unix") says it is there, host_time_unix()
 * gives a fixed moment, 2026-12-02 00:00:00 UTC (1796169600), so a
 * test's run is the same every time (compare with the native C only what
 * does not depend on the moment) */
static int nb_host_providers(void* u, int32_t* st, int* sp) {
    (void)u;
    char name[64];
    int32_t rv = mem_str((uint32_t)st[*sp - 1], name, sizeof name) == 0 && !strcmp(name, "host_time_unix") ? 1 : 0;
    st[*sp - 1] = rv;
    return 0;
}
static int nb_host_time_unix(void* u, int32_t* st, int* sp) { (void)u; st[(*sp)++] = 1796169600; return 0; }
/* drawing (qr.nb's qr_draw): taken and dropped; the rectangles counted */
static long g_rects;
static int nb_host_draw_fill(void* u, int32_t* st, int* sp) { (void)u; (void)st; *sp -= 3; return 0; }
static int nb_host_draw_rect(void* u, int32_t* st, int* sp) { (void)u; (void)st; *sp -= 4; g_rects++; return 0; }
static const nb_host_binding HOSTS[] = {
    { "host_providers", 1, 1, nb_host_providers, 0 },
    { "host_time_unix", 0, 1, nb_host_time_unix, 0 },
    { "host_card_read", 5, 1, nb_host_card_read, 0 },
    { "host_card_list", 4, 1, nb_host_card_list, 0 },
    { "host_twice", 1, 1, nb_host_twice, 0 },
    { "host_apply", 2, 1, nb_host_apply, 0 },
    { "host_data_read_at", 5, 1, nb_host_data_read_at, 0 },
    { "term_print", 2, 0, nb_term_print, 0 },
    { "host_draw_fill", 3, 0, nb_host_draw_fill, 0 },
    { "host_draw_rect", 4, 0, nb_host_draw_rect, 0 },
};

/* --with modules: their exported functions, called as the kernel calls
 * another module's function */
typedef struct { nb_program* p; const char* fn; int n, ret; } with_fn;
static long long g_with_insns, g_with_calls;
static int nb_with_call(void* u, int32_t* st, int* sp) {
    with_fn* w = u;
    int n = w->n, ret = w->ret;
    nb_interp_opts o = {0};
    nb_interp_result r = nb_interp_call(w->p, w->fn, st + *sp - n, n, &o);
    g_with_insns += r.insn_count; g_with_calls++;
    *sp -= n;
    if (ret) st[(*sp)++] = r.value;
    if (r.trapped) { printf("  trap in %s: %s\n", w->fn, o.trap_msg); return 1; }
    return 0;
}
static nb_host_binding g_hosts[1024];
static int g_nhosts;
static int with_load(const char* path) {
    char* src = slurp(path);
    if (!src) { printf("%s: cannot read\n", path); return -1; }
    nb_module* wm = nb_parse(src, path);
    if (!wm || nb_module_error_count(wm)) { printf("%s: does not parse\n", path); return -1; }
    /* its calls out: the hosts and the modules loaded before it (libm.nb
     * calls f64.nb and i64.nb); its host_data_read_at reads its own blocks */
    modctx* W = calloc(1, sizeof *W);
    const nb_meta* wmeta = nb_module_meta(wm);
    snprintf(W->name, sizeof W->name, "%s", wmeta && wmeta->name ? wmeta->name : "");
    blocks_load(W, src);
    nb_host_binding* hs = malloc(sizeof(nb_host_binding) * (size_t)(g_nhosts + 1));
    memcpy(hs, g_hosts, sizeof(nb_host_binding) * (size_t)g_nhosts);
    for (int i = 0; i < g_nhosts; i++) if (!strcmp(hs[i].name, "host_data_read_at")) hs[i].user = W;
    nb_bytecode* wb = nb_emit_bytecode(wm, 1);
    nb_program* wp = wb ? nb_program_link(wb, hs, g_nhosts) : NULL;
    if (!wp) { printf("%s: link failed\n", path); return -1; }
    W->p = wp;
    if (wmeta && wmeta->memory > 0) nb_program_set_initial_pages(wp, wmeta->memory);
    if (wmeta && wmeta->init && wmeta->init[0]) {
        nb_interp_opts o = {0};
        nb_interp_result r = nb_interp_call(wp, wmeta->init, NULL, 0, &o);
        if (r.trapped) { printf("%s: init TRAPPED %s\n", path, o.trap_msg); return -1; }
        printf("with:    %s's init: %d data blocks, %lld insns\n", W->name, W->nblk, (long long)r.insn_count);
    }
    int k = 0;
    for (int i = 0; i < nb_module_func_count(wm) && g_nhosts < 1024; i++) {
        const nb_func* f = nb_module_func(wm, i);
        if (!f->exported) continue;
        with_fn* u = calloc(1, sizeof *u);
        u->p = wp; u->fn = f->name; u->n = f->n_params; u->ret = f->ret != NB_T_NONE;
        g_hosts[g_nhosts++] = (nb_host_binding){ f->name, f->n_params, f->ret != NB_T_NONE, nb_with_call, u };
        k++;
    }
    printf("with:    %s (%d functions)\n", wmeta && wmeta->name ? wmeta->name : path, k);
    return 0;
}

typedef int (*fi0)(void); typedef int (*fi1)(int); typedef int (*fi2)(int, int);
typedef int (*fi3)(int, int, int); typedef int (*fi4)(int, int, int, int);
typedef float (*ff1)(float); typedef float (*ff2)(float, float); typedef float (*ff3)(float, float, float);

/* one `l` call: 64-bit and 32-bit whole numbers; 0 if right */
static int call64(nb_program* P, nb_module* m, const char* fn, char* p, int from_want, void* so, FILE* wantf,
                  int* ncalls, int* nright, long long* insns) {
    char sig[16] = {0}; int used = 0;
    if (sscanf(p, " %15s%n", sig, &used) != 1) return 1;
    p += used;
    int na = (int)strlen(sig) - 1;
    if (na < 0 || na > 4) { printf("  %s: at most 4 arguments\n", fn); return 1; }
    int64_t a[4] = {0};                    /* each argument as bits: a double's 64, a float's 32 */
    for (int k = 0; k < na; k++) {
        while (*p == ' ') p++;
        char* e;
        char t = sig[k + 1];
        if ((t == 'd' || t == 'f') && !strncmp(p, "bits:", 5)) a[k] = (int64_t)strtoull(p + 5, &e, 0);
        else if (t == 'd') { double d = strtod(p, &e); memcpy(&a[k], &d, 8); }
        else if (t == 'f') { float f = strtof(p, &e); a[k] = (uint32_t)fb(f); }
        else a[k] = *p == '-' ? (int64_t)strtoll(p, &e, 0) : (int64_t)strtoull(p, &e, 0);
        if (e == p) { printf("  %s: %d arguments wanted\n", fn, na); return 1; }
        p = e;
    }
    int64_t want = 0;
    if (from_want) {
        char* eq = strstr(p, "=");
        if (!eq) return 1;
        want = (int64_t)strtoll(eq + 1, NULL, 10);
    } else {
#ifndef PIPE_VIRT
        void* sym = dlsym(so, fn);
        if (!sym) { printf("  %s: not in the native library\n", fn); return 1; }
        /* the whole-number arguments in the integer registers, in order,
         * the double and float ones in the floating-point registers, in
         * order (both x86-64 and AArch64 pass them so); a float is the low
         * 32 bits of its register, so it goes as a double whose low word
         * is the float's bits, and comes back the same way */
        int64_t ia_[4] = {0}; double fa_[4] = {0}; int ni_ = 0, nf_ = 0;
        for (int k = 0; k < na; k++) {
            if (sig[k + 1] == 'd' || sig[k + 1] == 'f') memcpy(&fa_[nf_++], &a[k], 8);
            else ia_[ni_++] = a[k];
        }
        typedef int64_t (*gi)(int64_t, int64_t, int64_t, int64_t, double, double, double, double);
        typedef double (*gd)(int64_t, int64_t, int64_t, int64_t, double, double, double, double);
        if (sig[0] == 'd' || sig[0] == 'f') {
            double r = ((gd)sym)(ia_[0], ia_[1], ia_[2], ia_[3], fa_[0], fa_[1], fa_[2], fa_[3]);
            memcpy(&want, &r, 8);
            if (sig[0] == 'f') want = (int64_t)(uint32_t)want;
        } else {
            int64_t r = ((gi)sym)(ia_[0], ia_[1], ia_[2], ia_[3], fa_[0], fa_[1], fa_[2], fa_[3]);
            want = sig[0] == 'l' ? r : sig[0] == 'i' ? (int64_t)(int32_t)r : 0;
        }
        if (wantf) {
            fprintf(wantf, "l %s %s", fn, sig);
            for (int k = 0; k < na; k++)
                if (sig[k + 1] == 'd' || sig[k + 1] == 'f') fprintf(wantf, " bits:0x%llx", (unsigned long long)a[k]);
                else fprintf(wantf, " %lld", (long long)a[k]);
            fprintf(wantf, " = %lld\n", (long long)want);
        }
#else
        (void)so; (void)wantf;
        return 1;
#endif
    }
    int32_t ia[8]; int ni = 0;
    for (int k = 0; k < na; k++) {
        ia[ni++] = (int32_t)(uint32_t)a[k];
        if (sig[k + 1] == 'l' || sig[k + 1] == 'd') ia[ni++] = (int32_t)(uint32_t)((uint64_t)a[k] >> 32);
    }
    char nbfn[160], hifn[160];
    snprintf(nbfn, sizeof nbfn, "%s_%s", g_modname, fn);
    snprintf(hifn, sizeof hifn, "%s__hi", g_modname);
    nb_interp_opts o = {0};
    long long w0 = g_with_insns, c0 = g_with_calls;
    nb_interp_result r = nb_interp_call(P, nbfn, ia, ni, &o);
    int64_t got = (int64_t)r.value;
    if (!r.trapped && (sig[0] == 'l' || sig[0] == 'd')) {
        nb_interp_opts o2 = {0};
        nb_interp_result h = nb_interp_call(P, hifn, NULL, 0, &o2);
        got = (int64_t)(((uint64_t)(uint32_t)h.value << 32) | (uint32_t)r.value);
    }
    long long sub = g_with_insns - w0, subc = g_with_calls - c0;
    (*ncalls)++;
    *insns += r.insn_count + sub;
    if (sig[0] == 'i' || sig[0] == 'f') got = sig[0] == 'f' ? (int64_t)(uint32_t)got : (int64_t)(int32_t)got;
    int same = want == got;
    if (sig[0] == 'd') { double x, y; memcpy(&x, &want, 8); memcpy(&y, &got, 8); if (x != x && y != y) same = 1; }
    if (sig[0] == 'f') { float x = bf((int32_t)want), y = bf((int32_t)got); if (x != x && y != y) same = 1; }
    int ok = !r.trapped && (sig[0] == 'v' || same);
    *nright += ok;
    char what[200], as[3][40];
    for (int k = 0; k < 3; k++) {
        double d; memcpy(&d, &a[k], 8);
        if (k < na && sig[k + 1] == 'd') snprintf(as[k], sizeof as[k], "%.17g", d);
        else if (k < na && sig[k + 1] == 'f') snprintf(as[k], sizeof as[k], "%.9g", bf((int32_t)a[k]));
        else snprintf(as[k], sizeof as[k], "%lld", (long long)a[k]);
    }
    if (sig[0] == 'd' || sig[0] == 'f') {
        double g, w; memcpy(&g, &got, 8); memcpy(&w, &want, 8);
        if (sig[0] == 'f') { g = bf((int32_t)got); w = bf((int32_t)want); }
        snprintf(what, sizeof what, "%s(%s %s %s) = %.17g, C %.17g", fn, as[0], as[1], as[2], r.trapped ? 0.0 : g, w);
    } else
        snprintf(what, sizeof what, "%s(%s %s %s) = %lld, C %lld", fn, as[0], as[1], as[2],
                 r.trapped ? 0LL : (long long)got, (long long)want);
    printf("  %-56s %s%s%s (%d insns + %lld in %lld calls out)\n", what, ok ? "ok" : "WRONG", r.trapped ? " trap: " : "",
           r.trapped ? o.trap_msg : "", r.insn_count, sub, subc);
    return ok ? 0 : 1;
}

/* text in a WANT file: \n, \\ and \xHH for other bytes outside ' '..'~' */
static void esc(FILE* f, const char* t) {
    for (; *t; t++) {
        unsigned char c = (unsigned char)*t;
        if (c == '\n') fputs("\\n", f);
        else if (c == '\\') fputs("\\\\", f);
        else if (c < ' ' || c > '~') fprintf(f, "\\x%02x", c);
        else fputc(c, f);
    }
}
static void unesc(const char* t, char* out, int max) {
    int n = 0;
    while (*t && *t != '\n' && n < max - 1) {
        if (*t == '\\' && t[1] == 'n') { out[n++] = '\n'; t += 2; }
        else if (*t == '\\' && t[1] == '\\') { out[n++] = '\\'; t += 2; }
        else if (*t == '\\' && t[1] == 'x') { char h[3] = { t[2], t[3], 0 }; out[n++] = (char)strtol(h, NULL, 16); t += 4; }
        else out[n++] = *t++;
    }
    out[n] = 0;
}
/* `s fn a b ...`: int arguments, the result a C string (char *) compared
 * as text; `o fn a b ...`: int arguments and result, and what the call
 * printed (stdout; NB: the terminal lines term_print got) compared as
 * text. 0 if right. An argument in double quotes is a text ("a\"b",
 * \\, \n, \xHH): the C gets a char * to it; the module gets an address
 * in its memory where the text was written, as the kernel bridges a
 * string into the module called (here: the loader's 4 KB buffer in the
 * page NEos adds, unused after the init; all the texts of one call
 * together at most 4 KB). Up to 6 arguments. */
static char g_want_text[65536], g_got_text[65536];
static char g_arg_text[6][4096];
static int text_arg(char** pp, char* out, int max) {
    char* p = *pp;
    while (*p == ' ') p++;
    if (*p != '"') return 0;
    p++;
    int n = 0;
    while (*p && *p != '"' && n < max - 1) {
        if (*p == '\\' && p[1] == 'x' && p[2] && p[3]) { char h[3] = { p[2], p[3], 0 }; out[n++] = (char)strtol(h, NULL, 16); p += 4; }
        else if (*p == '\\' && p[1] == 'n') { out[n++] = '\n'; p += 2; }
        else if (*p == '\\' && p[1]) { out[n++] = p[1]; p += 2; }
        else out[n++] = *p++;
    }
    out[n] = 0;
    if (*p == '"') p++;
    *pp = p;
    return 1;
}
static int call_text(nb_program* P, nb_module* m, char kind, const char* fn, char* p, int from_want, void* so, FILE* wantf,
                     int* ncalls, int* nright, long long* insns) {
    int32_t x[6] = {0}; int n = 0, used = 0; double d;
    int64_t nx[6] = {0};
    int istext[6] = {0}, isout[6] = {0};
    const char* args_from = p;
    for (;;) {
        if (n >= 6) break;
        if (text_arg(&p, g_arg_text[n], sizeof g_arg_text[n])) { istext[n] = 1; nx[n] = (int64_t)(intptr_t)g_arg_text[n]; n++; continue; }
        /* @N: an out buffer of N bytes (zeroed); what is in it after the
         * call is compared too (as a line `[out] TEXT` after the printed) */
        { int k = 0, nn = 0; while (p[k] == ' ') k++;
          if (p[k] == '@' && sscanf(p + k + 1, "%d%n", &nn, &used) == 1 && nn > 0 && nn <= 4096) {
            p += k + 1 + used; isout[n] = nn; memset(g_arg_text[n], 0, sizeof g_arg_text[n]);
            nx[n] = (int64_t)(intptr_t)g_arg_text[n]; n++; continue; } }
        if (sscanf(p, " %lf%n", &d, &used) != 1) break;
        p += used; x[n] = (int32_t)(int64_t)d; nx[n] = x[n]; n++;
    }
    int args_len = (int)(p - args_from);
    /* the texts into the module's memory (the page NEos adds: at its
     * byte 16, the loader's buffer) */
    {
        const nb_meta* mt = nb_module_meta(m);
        uint32_t at = (uint32_t)((mt && mt->memory > 1 ? mt->memory - 1 : 0) * 65536 + 16), end = at + 4096;
        for (int k = 0; k < n; k++) {
            if (!istext[k] && !isout[k]) continue;
            size_t len = isout[k] ? (size_t)isout[k] : strlen(g_arg_text[k]) + 1;
            if (at + len > end) { printf("  %s: the texts are longer than 4 KB together\n", fn); return 1; }
            if (isout[k]) memset(g_arg_text[k], 0, len);
            nb_program_mem_write(P, at, (const uint8_t*)g_arg_text[k], len);
            x[k] = (int32_t)at;
            at += (uint32_t)len;
        }
    }
    int32_t want = 0;
    g_want_text[0] = 0;
    if (from_want) {
        char* eq = strstr(p, "= ");
        if (!eq) return 1;
        if (kind == 'o') { want = (int32_t)strtol(eq + 2, NULL, 10); char* t = strstr(eq, " ~ "); if (t) unesc(t + 3, g_want_text, sizeof g_want_text); }
        else unesc(eq + 2, g_want_text, sizeof g_want_text);
    } else {
#ifndef PIPE_VIRT
        void* sym = dlsym(so, fn);
        if (!sym) { printf("  %s: not in the native library\n", fn); return 1; }
        typedef int64_t (*g6)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);
        if (kind == 's') {
            const char* r = (const char*)(intptr_t)((g6)sym)(nx[0], nx[1], nx[2], nx[3], nx[4], nx[5]);
            snprintf(g_want_text, sizeof g_want_text, "%s", r ? r : "(null)");
        } else {
            /* the native C's stdout into a file for the call */
            fflush(stdout);
            FILE* t = tmpfile();
            int saved = dup(1);
            dup2(fileno(t), 1);
            want = (int32_t)((g6)sym)(nx[0], nx[1], nx[2], nx[3], nx[4], nx[5]);
            fflush(stdout);
            dup2(saved, 1); close(saved);
            fseek(t, 0, SEEK_SET);
            size_t k = fread(g_want_text, 1, sizeof g_want_text - 1, t);
            g_want_text[k] = 0;
            fclose(t);
            for (int b = 0; b < n; b++)
                if (isout[b]) snprintf(g_want_text + strlen(g_want_text), sizeof g_want_text - strlen(g_want_text), "[out] %.*s\n", isout[b], g_arg_text[b]);
        }
        if (wantf) {
            fprintf(wantf, "%c %s %.*s", kind, fn, args_len, args_from);
            if (kind == 'o') fprintf(wantf, " = %d ~ ", (int)want); else fprintf(wantf, " = ");
            esc(wantf, g_want_text); fputc('\n', wantf);
        }
#else
        (void)so; (void)wantf; return 1;
#endif
    }
    char nbfn[160];
    snprintf(nbfn, sizeof nbfn, "%s_%s", g_modname, fn);
    if (!nb_module_find_func(m, nbfn)) snprintf(nbfn, sizeof nbfn, "%s", fn);
    nb_interp_opts o = {0};
    long long w0 = g_with_insns;
    g_outn = 0; g_out[0] = 0;
    nb_interp_result r = nb_interp_call(P, nbfn, x, n, &o);
    (*ncalls)++;
    *insns += r.insn_count + (g_with_insns - w0);
    int ok = !r.trapped;
    if (kind == 's') {
        if (ok && mem_str((uint32_t)r.value, g_got_text, sizeof g_got_text) != 0) snprintf(g_got_text, sizeof g_got_text, "(not a string at %d)", r.value);
        if (!ok) g_got_text[0] = 0;
        ok = ok && !strcmp(g_got_text, g_want_text);
    } else {
        snprintf(g_got_text, sizeof g_got_text, "%s", g_out);
        for (int b = 0; b < n; b++) {
            if (!isout[b]) continue;
            char ob[4097] = {0}; size_t got = 0;
            nb_program_mem_read(P, (uint32_t)x[b], (uint8_t*)ob, (size_t)isout[b], &got);
            snprintf(g_got_text + strlen(g_got_text), sizeof g_got_text - strlen(g_got_text), "[out] %.*s\n", isout[b], ob);
        }
        ok = ok && r.value == want && !strcmp(g_got_text, g_want_text);
    }
    *nright += ok;
    char shown[120];
    snprintf(shown, sizeof shown, "%s", g_got_text);
    for (char* c = shown; *c; c++) if (*c == '\n') *c = '|';
    if (kind == 'o') printf("  %s(%d %d %d) = %d, C %d, printed \"%s\" %s%s%s (%lld insns + %lld in calls out)\n", fn, x[0], x[1], x[2],
                            r.value, want, shown, ok ? "ok" : "WRONG", r.trapped ? " trap: " : "", r.trapped ? o.trap_msg : "",
                            (long long)r.insn_count, g_with_insns - w0);
    else printf("  %s(%d %d %d) = \"%s\" %s%s%s (%lld insns + %lld in calls out)\n", fn, x[0], x[1], x[2], shown,
                ok ? "ok" : "WRONG", r.trapped ? " trap: " : "", r.trapped ? o.trap_msg : "", (long long)r.insn_count, g_with_insns - w0);
    if (!ok) {
        printf("    want: \""); esc(stdout, g_want_text); printf("\"\n");
        printf("    got:  \""); esc(stdout, g_got_text); printf("\"\n");
    }
    return ok ? 0 : 1;
}

int main(int argc, char** argv) {
    for (size_t h = 0; h < sizeof HOSTS / sizeof HOSTS[0]; h++) g_hosts[g_nhosts++] = HOSTS[h];
    while (argc > 2 && !strcmp(argv[1], "--files")) { g_files = argv[2]; argv += 2; argc -= 2; }
    while (argc > 2 && !strcmp(argv[1], "--with")) {
        if (with_load(argv[2])) return 1;
        argv += 2; argc -= 2;
    }
    if (argc < 2) { fprintf(stderr, "usage: piperun [--with OTHER.nb ...] MODULE.nb [NATIVE.so CALLS [WANT] | WANT]\n"); return 2; }
    int fails = 0;
    char* src = slurp(argv[1]);
    if (!src) { printf("%s: cannot read\n", argv[1]); return 1; }
    nb_module* m = nb_parse(src, argv[1]);
    int perr = m ? nb_module_error_count(m) : 1;
    printf("parse:   %s (%d errors)\n", perr ? "FAILED" : "ok", perr);
    for (int i = 0; m && i < perr && i < 10; i++) {
        const nb_error* e = nb_module_error(m, i);
        printf("  line %d: %s\n", e->line, e->message);
    }
    if (perr) return 1;
    nb_validation* v = nb_validate(m);
    int verr = nb_validation_error_count(v), vwarn = nb_validation_warning_count(v);
    printf("checker: %s (%d errors, %d warnings)\n", verr || vwarn ? "FAILED" : "ok", verr, vwarn);
    for (int i = 0, shown = 0; i < nb_validation_count(v) && shown < 12; i++) {
        const nb_issue* is = nb_validation_issue(v, i);
        if (is->sev < NB_SEV_WARNING) continue;
        printf("  %s %s line %d: %s\n", is->sev == NB_SEV_ERROR ? "error" : "warning",
               is->func ? is->func : "-", is->line, is->message);
        shown++;
    }
    if (verr || vwarn) fails++;
    const nb_meta* meta = nb_module_meta(m);
    snprintf(g_modname, sizeof g_modname, "%s", meta && meta->name ? meta->name : "");
    blocks_load(&g_main, src);
    /* the shell keeps 12 data blocks a module (DATA_MAX in
     * shell/shell_host.c): more and NEos would never copy the rest in */
    if (g_nblk > 12) { printf("blocks:  %d data blocks, the shell keeps 12: FAILED\n", g_nblk); fails++; }
    /* and the footer's `data:` value (their names) in 78 characters (CAS10_VAL less its 0, and merge_update writes a name back only while the list stays under 79) */
    const char* dl = strstr(src, "\n// data:");
    if (dl) {
        dl += 9; while (*dl == ' ') dl++;
        int n = 0; while (dl[n] && dl[n] != '\n') n++;
        while (n > 0 && dl[n - 1] == ' ') n--;
        if (n > 78) { printf("blocks:  the footer's data: list is %d characters, the shell writes back 78: FAILED\n", n); fails++; }
    }
    nb_bytecode* bc = nb_emit_bytecode(m, 1);
    if (!bc) { printf("bytecode: FAILED\n"); return 1; }
    nb_program* P = nb_program_link(bc, g_hosts, g_nhosts);
    if (!P) { printf("link: FAILED\n"); return 1; }
    g_prog = P;
    if (meta && meta->memory > 0) nb_program_set_initial_pages(P, meta->memory);
    if (meta && meta->init && meta->init[0]) {
        nb_interp_opts o = {0};
        nb_interp_result r = nb_interp_call(P, meta->init, NULL, 0, &o);
        if (r.trapped) { printf("init %s: TRAPPED %s\n", meta->init, o.trap_msg); return 1; }
        printf("init:    ok (%d data blocks, %d reads, %lld insns)\n", g_nblk, g_reads, (long long)r.insn_count);
    }
    if (argc == 2) { printf("%s\n", fails ? "FAILED" : "PASSED"); return fails ? 1 : 0; }
#ifdef NB_NATIVE_AT_LINK
    printf("native:  %d functions compiled to AArch64 code\n", nb_program_native_count(P));
#endif
    /* the C's answers: from the native library (and written to WANT), or
     * from a WANT file written before (QEMU virt: no dlopen there) */
    void* so = NULL;
    FILE* wantf = NULL;
    char* calls;
    int from_want = argc == 3;
    if (from_want) calls = slurp(argv[2]);
    else {
#ifdef PIPE_VIRT
        printf("no shared libraries here: give a WANT file\n"); return 1;
#else
        so = dlopen(argv[2], RTLD_NOW);
        if (!so) { printf("dlopen: %s\n", dlerror()); return 1; }
        calls = slurp(argv[3]);
        if (argc > 4) wantf = fopen(argv[4], "w");
#endif
    }
    if (!calls) { printf("%s: cannot read\n", argv[from_want ? 2 : 3]); return 1; }
    int ncalls = 0, nright = 0;
    long long insns = 0;
    /* (not strtok: the native C called below may use strtok itself) */
    for (char *line = calls, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        while (*line == ' ') line++;
        if (!*line || *line == '#') continue;
        char kind = line[0]; char fn[64] = {0}; double a[4] = {0}; int n = 0;
        char* p = line + 1; int used = 0;
        if (sscanf(p, " %63s%n", fn, &used) != 1) continue;
        p += used;
        if (kind == 'l') { fails += call64(P, m, fn, p, from_want, so, wantf, &ncalls, &nright, &insns); continue; }
        if (kind == 's' || kind == 'o') { fails += call_text(P, m, kind, fn, p, from_want, so, wantf, &ncalls, &nright, &insns); continue; }
        if (kind == 't') {
            /* `t fn a b ... ~ TEXT`: the call must trap with TEXT in the
             * message (C's undefined behaviour that WebAssembly traps on,
             * e.g. a call through a bad function pointer; the native C is
             * not called) */
            char* tl = strchr(p, '~');
            if (!tl) { printf("  %s: a t line needs ~ TEXT\n", fn); fails++; continue; }
            *tl = 0;
            char* text = tl + 1; while (*text == ' ') text++;
            int32_t ta[6] = {0}; int tn = 0;
            /* (part 8) also "TEXT" and @N arguments, written into the
             * module's memory as call_text does */
            const nb_meta* tmt = nb_module_meta(m);
            uint32_t tat = (uint32_t)((tmt && tmt->memory > 1 ? tmt->memory - 1 : 0) * 65536 + 16);
            const char* targs = p;
            for (;;) {
                if (tn >= 6) break;
                if (text_arg(&p, g_arg_text[tn], sizeof g_arg_text[tn])) {
                    size_t len = strlen(g_arg_text[tn]) + 1;
                    nb_program_mem_write(P, tat, (const uint8_t*)g_arg_text[tn], len);
                    ta[tn++] = (int32_t)tat; tat += (uint32_t)len; continue;
                }
                { int k = 0, nn = 0; while (p[k] == ' ') k++;
                  if (p[k] == '@' && sscanf(p + k + 1, "%d%n", &nn, &used) == 1 && nn > 0 && nn <= 4096) {
                      p += k + 1 + used; ta[tn++] = (int32_t)tat; tat += (uint32_t)nn; continue; } }
                if (sscanf(p, " %lf%n", &a[tn < 4 ? tn : 3], &used) != 1) break;
                p += used; ta[tn] = (int32_t)(int64_t)a[tn < 4 ? tn : 3]; tn++;
            }
            if (wantf) {
                fprintf(wantf, "t %s %.*s ~ %s\n", fn, (int)(p - targs), targs, text);
            }
            char tfn[160];
            snprintf(tfn, sizeof tfn, "%s_%s", g_modname, fn);
            if (!nb_module_find_func(m, tfn)) snprintf(tfn, sizeof tfn, "%s", fn);
            nb_interp_opts o = {0};
            nb_interp_result r = nb_interp_call(P, tfn, ta, tn, &o);
            ncalls++;
            int ok = r.trapped && strstr(o.trap_msg, text) != NULL;
            nright += ok; if (!ok) fails++;
            printf("  %-56s %s (trap: %s; wanted a trap with \"%s\")\n", fn, ok ? "ok" : "WRONG",
                   r.trapped ? o.trap_msg : "none", text);
            continue;
        }
        while (n < 4 && sscanf(p, " %lf%n", &a[n], &used) == 1) { p += used; n++; }
        int32_t want = 0;                  /* C's answer, as bits */
        if (from_want) {
            char* eq = strstr(p, "=");
            if (!eq) continue;
            want = (int32_t)strtol(eq + 1, NULL, 10);
        } else {
#ifndef PIPE_VIRT
            void* sym = dlsym(so, fn);
            if (!sym) { printf("  %s: not in the native library\n", fn); fails++; continue; }
            int x[4]; for (int k = 0; k < 4; k++) x[k] = (int)(int64_t)a[k];
            float f[4]; for (int k = 0; k < 4; k++) f[k] = (float)a[k];
            if (kind == 'g') want = n == 1 ? ((int (*)(float))sym)(f[0]) : ((int (*)(float, float))sym)(f[0], f[1]);
            else if (kind == 'u') want = fb(n == 1 ? ((float (*)(int))sym)(x[0]) : ((float (*)(int, int))sym)(x[0], x[1]));
            else if (kind == 'f') want = fb(n == 1 ? ((ff1)sym)(f[0]) : n == 2 ? ((ff2)sym)(f[0], f[1]) : ((ff3)sym)(f[0], f[1], f[2]));
            else want = n == 0 ? ((fi0)sym)() : n == 1 ? ((fi1)sym)(x[0]) : n == 2 ? ((fi2)sym)(x[0], x[1])
                      : n == 3 ? ((fi3)sym)(x[0], x[1], x[2]) : ((fi4)sym)(x[0], x[1], x[2], x[3]);
            if (wantf) {
                fprintf(wantf, "%c %s", kind, fn);
                for (int k = 0; k < n; k++) fprintf(wantf, " %.17g", a[k]);
                fprintf(wantf, " = %d\n", (int)want);
            }
#endif
        }
        char nbfn[160];
        snprintf(nbfn, sizeof nbfn, "%s_%s", g_modname, fn);
        if (!nb_module_find_func(m, nbfn)) snprintf(nbfn, sizeof nbfn, "%s", fn);
        int fargs = kind == 'f' || kind == 'g';
        int32_t ia[4]; for (int k = 0; k < n; k++) ia[k] = fargs ? fb((float)a[k]) : (int32_t)(int64_t)a[k];
        nb_interp_opts o = {0};
        long long w0 = g_with_insns;
        nb_interp_result r = nb_interp_call(P, nbfn, ia, n, &o);
        ncalls++;
        insns += r.insn_count + (g_with_insns - w0);
        int ok = !r.trapped && (kind == 'v' || want == r.value);
        nright += ok; if (!ok) fails++;
        char what[200];
        if (kind == 'f' || kind == 'u')
            snprintf(what, sizeof what, "%s(%g %g %g) = %g, C %g", fn, a[0], a[1], a[2], r.trapped ? 0.0 : bf(r.value), bf(want));
        else
            snprintf(what, sizeof what, "%s(%g %g %g) = %d, C %d", fn, a[0], a[1], a[2], r.trapped ? 0 : r.value, want);
        printf("  %-56s %s%s%s (%lld insns)\n", what, ok ? "ok" : "WRONG", r.trapped ? " trap: " : "",
               r.trapped ? o.trap_msg : "", (long long)r.insn_count);
    }
    if (wantf) fclose(wantf);
    printf("calls:   %d of %d right, %lld NB instructions\n", nright, ncalls, insns);
    printf("%s\n", fails ? "FAILED" : "PASSED");
    return fails ? 1 : 0;
}
