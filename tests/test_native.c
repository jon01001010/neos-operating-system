/* test_native.c — the native compiler against the interpreter.
 *
 * Runs on AArch64 only (make check-native runs it under QEMU's virt
 * machine). Every NB module named on the command line is loaded twice:
 * once interpreted, once compiled to native code. Then every function
 * of the module is called on both, the same way and in the same order,
 * with several sets of arguments, and after each call the two must
 * agree on everything the caller can see:
 *   trapped or not, the trap message, the return value, the number of
 *   instructions counted, every host call made (name and arguments, in
 *   order), the globals and the whole linear memory.
 * Host functions are stubs that record the call and return a value
 * derived from the call, the same for both.
 *
 * An Opcode example (`// format: opcode`, its program in the data block
 * `source`) is first compiled to NB by the Opcode compiler module, as the
 * IDE does, and that NB is what is tested.
 *
 * Usage: nativediff HOST.c... GENESIS_OPCODE.NB FILE.nb...
 * (the .c files, shell/shell_host.c and host/*.c, are read for the host
 * functions' signatures.)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"
#include "nb_interp_priv.h"
#include "nb_native.h"

#define BUDGET 3000000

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

/* ─── Known signatures: host functions and every module's exports ─── */

typedef struct { char name[64]; int np, ret; } sig;
static sig g_sigs[8192];
static int g_nsigs;

static void sig_add(const char* name, int np, int ret) {
    for (int i = 0; i < g_nsigs; i++) if (!strcmp(g_sigs[i].name, name)) return;
    if (g_nsigs >= 8192 || strlen(name) >= 64) return;
    strcpy(g_sigs[g_nsigs].name, name);
    g_sigs[g_nsigs].np = np;
    g_sigs[g_nsigs].ret = ret;
    g_nsigs++;
}
static const sig* sig_find(const char* name) {
    for (int i = 0; i < g_nsigs; i++) if (!strcmp(g_sigs[i].name, name)) return &g_sigs[i];
    return NULL;
}
static void read_host_sigs(const char* shell_host_c) {
    char* s = slurp(shell_host_c);
    if (!s) return;
    for (char* p = s; (p = strstr(p, "{ \"")) != NULL; p++) {
        char mod[64], fn[64];
        int np, ret;
        char ty[32], rt[32];
        if (sscanf(p, "{ \"%63[^\"]\", \"%63[^\"]\", %d, %d }", mod, fn, &np, &ret) == 4)
            sig_add(fn, np, ret);
        else if (sscanf(p, "{ \"%63[^\"]\", %31[a-z0-9_], %d, %31[A-Z0-9_]", fn, ty, &np, rt) == 4)
            sig_add(fn, np, strcmp(rt, "WT_VOID") != 0);
    }
    free(s);
}

/* ─── Host stubs ─────────────────────────────────────────────────── */

typedef struct { const char* name; int np, ret; int side; } stub;
/* side: which of the two programs (0 interpreted, 1 native) */
static uint64_t g_log[2];
static int g_ncalls[2];
static char g_first[2][200];   /* the first host call of the last call */

static uint64_t mix(uint64_t h, uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h;
}
static uint64_t hash_str(const char* s) {
    uint64_t h = 1469598103934665603ull;
    while (*s) { h ^= (unsigned char)*s++; h *= 1099511628211ull; }
    return h;
}

static int host_stub(void* user, int32_t* stack, int* sp) {
    stub* h = (stub*)user;
    int side = h->side;
    uint64_t x = hash_str(h->name);
    for (int i = 0; i < h->np; i++) x = mix(x, (uint32_t)stack[*sp - h->np + i]);
    g_log[side] = mix(g_log[side], x);
    if (g_ncalls[side]++ == 0) {
        int at = snprintf(g_first[side], sizeof g_first[side], "%s", h->name);
        for (int i = 0; i < h->np && at < 180; i++)
            at += snprintf(g_first[side] + at, sizeof g_first[side] - at, " %d", stack[*sp - h->np + i]);
    }
    *sp -= h->np;
    if (h->ret) {
        /* something small and varied, the same for both sides */
        int32_t v = (int32_t)(x % 97);
        if (strstr(h->name, "width")) v = 64;
        else if (strstr(h->name, "height")) v = 48;
        stack[(*sp)++] = v;
    }
    return 0;
}

/* ─── Loading ────────────────────────────────────────────────────── */

typedef struct {
    nb_module* m;
    nb_bytecode* bc;
    nb_program* p[2];
    stub* stubs[2];
    nb_host_binding* hb[2];
    int nh;
} loaded;

static void unload(loaded* L) {
    for (int s = 0; s < 2; s++) {
        if (L->p[s]) nb_program_free(L->p[s]);
        free(L->stubs[s]);
        free(L->hb[s]);
    }
    if (L->bc) nb_bytecode_free(L->bc);
    if (L->m) nb_free(L->m);
    memset(L, 0, sizeof *L);
}

static int load2(loaded* L, const char* text, const char* name, const char** why) {
    memset(L, 0, sizeof *L);
    L->m = nb_parse(text, name);
    if (!L->m || nb_module_error_count(L->m)) { *why = "parse error"; return -1; }
    L->bc = nb_emit_bytecode(L->m, 1);
    if (!L->bc) { *why = "emit failed"; return -1; }
    /* host bindings: every call target that is not a function here */
    const char* names[512];
    int np[512], ret[512], n = 0;
    for (int i = 0; i < nb_module_extern_count(L->m) && n < 512; i++) {
        const nb_extern* ex = nb_module_extern(L->m, i);
        if (!ex || nb_bytecode_find(L->bc, ex->name)) continue;
        names[n] = ex->name; np[n] = ex->n_params; ret[n] = ex->ret != NB_T_NONE; n++;
    }
    for (int fi = 0; fi < nb_bytecode_func_count(L->bc); fi++) {
        const nb_emitted_func* ef = nb_bytecode_func(L->bc, fi);
        for (int ci = 0; ci < ef->n_call_sites; ci++) {
            const char* t = ef->call_targets[ci];
            if (nb_bytecode_find(L->bc, t)) continue;
            int known = 0;
            for (int k = 0; k < n; k++) if (!strcmp(names[k], t)) known = 1;
            if (known) continue;
            const sig* sg = sig_find(t);
            if (!sg) { static char w[128]; snprintf(w, sizeof w, "no signature for %s", t); *why = w; return -1; }
            if (n >= 512) { *why = "too many hosts"; return -1; }
            names[n] = sg->name; np[n] = sg->np; ret[n] = sg->ret; n++;
        }
    }
    L->nh = n;
    const nb_meta* meta = nb_module_meta(L->m);
    for (int s = 0; s < 2; s++) {
        L->stubs[s] = calloc((size_t)n + 1, sizeof(stub));
        L->hb[s] = calloc((size_t)n + 1, sizeof(nb_host_binding));
        for (int k = 0; k < n; k++) {
            L->stubs[s][k].name = names[k];
            L->stubs[s][k].np = np[k];
            L->stubs[s][k].ret = ret[k];
            L->stubs[s][k].side = s;
            L->hb[s][k].name = names[k];
            L->hb[s][k].n_params = np[k];
            L->hb[s][k].returns = ret[k];
            L->hb[s][k].fn = host_stub;
            L->hb[s][k].user = &L->stubs[s][k];
        }
        L->p[s] = nb_program_link(L->bc, L->hb[s], n);
        if (!L->p[s]) { *why = "link failed"; return -1; }
        nb_program_set_initial_pages(L->p[s], meta && meta->memory > 0 ? meta->memory : 1);
    }
    nb_program_drop_native(L->p[0]);
    return 0;
}

/* ─── Comparing ──────────────────────────────────────────────────── */

static int g_fail, g_calls, g_traps, g_funcs_native, g_funcs, g_modules;
static uint64_t g_ticks[2];     /* time spent in the calls, each side */
static long long g_mod_insns;

static uint64_t ticks(void) {
    uint64_t t;
    __asm__ volatile("isb\n mrs %0, cntvct_el0" : "=r"(t));
    return t;
}
static long long g_insns;

static uint64_t hash_mem(nb_program* p) {
    uint64_t h = 0;
    size_t n = nb_program_mem_size(p);
    static uint8_t m[65536];
    for (size_t at = 0; at < n; at += sizeof m) {
        size_t got = 0;
        if (nb_program_mem_read(p, (uint32_t)at, m, sizeof m, &got) != 0) break;
        for (size_t i = 0; i + 8 <= got; i += 8) {
            uint64_t v;
            memcpy(&v, m + i, 8);
            if (v) h = mix(h, v ^ (at + i));
        }
    }
    return h;
}

/* Make the native side's state the interpreter's (after a budget trap,
 * where the native code may have run a few instructions further). */
static void resync(loaded* L) {
    nb_program *a = L->p[0], *b = L->p[1];
    nb_program_mem_copy(b, a);
    memcpy(b->globals, a->globals, sizeof(int32_t) * (size_t)a->n_globals);
}

static void call_both(loaded* L, const char* mod, const char* fn,
                      const int32_t* args, int n) {
    nb_interp_result r[2];
    char msg[2][256];
    uint64_t log[2];
    for (int s = 0; s < 2; s++) {
        nb_interp_opts o;
        memset(&o, 0, sizeof o);
        o.instructions_max = BUDGET;
        g_log[s] = 0;
        g_ncalls[s] = 0;
        g_first[s][0] = 0;
        uint64_t t0 = ticks();
        r[s] = nb_interp_call(L->p[s], fn, args, n, &o);
        g_ticks[s] += ticks() - t0;
        memcpy(msg[s], o.trap_msg, sizeof msg[s]);
        log[s] = mix(g_log[s], (uint64_t)g_ncalls[s]);
    }
    g_calls++;
    g_insns += r[0].insn_count;
    g_mod_insns += r[0].insn_count;
    int limit = r[0].trapped && strstr(msg[0], "instruction limit");
    if (r[0].trapped) g_traps++;
    const char* bad = NULL;
    if (r[0].trapped != r[1].trapped) bad = "trapped";
    else if (r[0].trapped && strcmp(msg[0], msg[1])) bad = "trap message";
    else if (!r[0].trapped && r[0].returns != r[1].returns) bad = "returns";
    else if (!r[0].trapped && r[0].returns && r[0].value != r[1].value) bad = "value";
    else if (r[0].insn_count != r[1].insn_count) bad = "instruction count";
    else if (!limit && log[0] != log[1]) bad = "host calls";
    /* the address space; what is held may differ (native code joins a
     * module's two pieces when it reaches the high one often) */
    else if (!limit && nb_program_mem_size(L->p[0]) != nb_program_mem_size(L->p[1])) bad = "memory size";
    else if (!limit && memcmp(L->p[0]->globals, L->p[1]->globals,
                              sizeof(int32_t) * (size_t)L->p[0]->n_globals)) bad = "globals";
    else if (!limit && hash_mem(L->p[0]) != hash_mem(L->p[1])) bad = "memory";
    if (bad) {
        g_fail++;
        if (g_fail <= 40) {
            printf("  MISMATCH %s.%s(", mod, fn);
            for (int i = 0; i < n; i++) printf("%s%d", i ? "," : "", args[i]);
            printf("): %s\n", bad);
            for (int s = 0; s < 2; s++)
                printf("    %s: trapped %d value %d insns %d hosts %d [%s] %s\n",
                       s ? "native" : "interp", r[s].trapped, r[s].value,
                       r[s].insn_count, g_ncalls[s], g_first[s],
                       r[s].trapped ? msg[s] : "");
        }
        resync(L);
    } else if (limit) resync(L);
}

static uint32_t g_rng = 12345;
static uint32_t rnd(void) { g_rng = g_rng * 1103515245u + 12345u; return g_rng >> 8; }

static void test_module(const char* name, const char* text) {
    loaded L;
    const char* why = "";
    if (load2(&L, text, name, &why) != 0) {
        printf("  %-28s skipped: %s\n", name, why);
        unload(&L);
        return;
    }
    nb_native_info info;
    int nn = nb_program_compile_native(L.p[1], &info);
    g_modules++;
    g_funcs += info.n_funcs;
    g_funcs_native += nn > 0 ? nn : 0;
    printf("  %-28s %d/%d native, %u bytes%s%s\n", name, nn, info.n_funcs,
           (unsigned)info.code_bytes, info.reason[0] ? "; " : "", info.reason);
    int before = g_fail;
    g_ticks[0] = g_ticks[1] = 0;
    g_mod_insns = 0;
    int nf = nb_module_func_count(L.m);
    /* _globals_init and init first, as the loader does */
    static const char* first[] = { "_globals_init", "init", NULL };
    for (int k = 0; first[k]; k++) {
        const nb_func* f = nb_module_find_func(L.m, first[k]);
        if (f && f->n_params == 0) call_both(&L, name, first[k], NULL, 0);
    }
    for (int round = 0; round < 4; round++) {
        for (int i = 0; i < nf; i++) {
            const nb_func* f = nb_module_func(L.m, i);
            if (!f || f->n_params > 16) continue;
            int32_t a[16];
            for (int k = 0; k < f->n_params; k++) {
                int isf = f->params[k].type == NB_T_F32;
                int32_t v;
                switch (round) {
                case 0: v = 0; break;
                case 1: v = k + 1; break;
                case 2: v = (int32_t)(rnd() % 64); break;
                default: v = (int32_t)(rnd() % 2000) - 1000; break;
                }
                if (isf) { float fv = (float)v * 0.37f; memcpy(&v, &fv, 4); }
                a[k] = v;
            }
            call_both(&L, name, f->name, a, f->n_params);
        }
        /* the frame functions a few more times */
        static const char* again[] = { "tick", "draw", "frame", "update", "step", NULL };
        for (int k = 0; again[k]; k++) {
            const nb_func* f = nb_module_find_func(L.m, again[k]);
            if (f && f->n_params == 0)
                for (int t = 0; t < 3; t++) call_both(&L, name, again[k], NULL, 0);
        }
    }
    if (g_fail > before) printf("  %s: %d mismatches\n", name, g_fail - before);
    /* how much faster, where there was enough work to time (emulated
     * time: a rough guide only) */
    if (g_mod_insns > 2000000 && g_ticks[1] > 0)
        printf("  %-28s %lld instructions, native %.1fx the interpreter's speed\n",
               name, g_mod_insns, (double)g_ticks[0] / (double)g_ticks[1]);
    unload(&L);
}

/* ─── Opcode examples ────────────────────────────────────────────── */

/* The Opcode compiler, native, with the host_data_read it needs for its
 * runtime block (as the shell serves it: the block's lines joined). */
static nb_program* g_oc;
static char g_rt[65536];
static int g_rt_len;

static int read_block(const char* text, const char* name, char* out, int max) {
    char head[64];
    snprintf(head, sizeof head, "// data %s\n", name);
    const char* p = strstr(text, head);
    int n = 0;
    if (!p) return -1;
    p += strlen(head);
    while (!strncmp(p, "//|", 3)) {
        p += 3;
        if (*p == ' ') p++;
        while (*p && *p != '\n' && n < max - 2) out[n++] = *p++;
        out[n++] = '\n';
        if (*p) p++;
    }
    out[n] = 0;
    return n;
}

static int oc_data_read(void* user, int32_t* stack, int* sp) {
    (void)user;
    int32_t dst = stack[*sp - 2], max = stack[*sp - 1];
    *sp -= 4;
    int n = g_rt_len < max ? g_rt_len : max;
    if (n < 0 || nb_program_mem_write(g_oc, (uint32_t)dst, (const uint8_t*)g_rt,
                                      (size_t)n) != 0) n = -1;
    stack[(*sp)++] = n;
    return 0;
}

static int load_compiler(const char* text) {
    static nb_host_binding hb[1] = { { "host_data_read", 4, 1, oc_data_read, NULL } };
    g_rt_len = read_block(text, "runtime", g_rt, sizeof g_rt);
    if (g_rt_len > 0) g_rt_len--;
    nb_module* m = nb_parse(text, "genesis_opcode");
    if (!m || nb_module_error_count(m)) return -1;
    nb_bytecode* bc = nb_emit_bytecode(m, 1);
    if (!bc) return -1;
    g_oc = nb_program_link(bc, hb, 1);
    const nb_meta* meta = nb_module_meta(m);
    if (g_oc) nb_program_set_initial_pages(g_oc, meta && meta->memory > 0 ? meta->memory : 1);
    nb_bytecode_free(bc);
    nb_free(m);
    if (!g_oc || nb_program_compile_native(g_oc, NULL) <= 0) return -1;
    nb_interp_opts o;
    memset(&o, 0, sizeof o);
    nb_interp_call(g_oc, "oc_init", NULL, 0, &o);
    return 0;
}

static int opcode_compile(const char* src, char* out, int max) {
    nb_program* p = g_oc;
    nb_interp_opts o;
    memset(&o, 0, sizeof o);
    o.instructions_max = 50000000;
    nb_interp_result r = nb_interp_call(p, "oc_input", NULL, 0, &o);
    if (r.trapped) { printf("  (oc_input trapped: %s)\n", o.trap_msg); return -1; }
    size_t len = strlen(src);
    if (nb_program_mem_write(p, (uint32_t)r.value, (const uint8_t*)src, len) != 0) { printf("  (cannot write the source at %d, %d bytes)\n", r.value, (int)len); return -1; }
    int32_t args[2] = { r.value, (int32_t)len };
    r = nb_interp_call(p, "oc_compile", args, 2, &o);
    if (r.trapped) { printf("  (the Opcode compiler trapped: %s)\n", o.trap_msg); return -1; }
    if (r.value < 0) {
        char err[160] = "";
        size_t got = 0;
        nb_interp_result e = nb_interp_call(p, "oc_errmsg", NULL, 0, &o);
        nb_program_mem_read(p, (uint32_t)e.value, (uint8_t*)err, sizeof err - 1, &got);
        err[sizeof err - 1] = 0;
        printf("  (Opcode error: %s)\n", err);
        return -1;
    }
    if (r.value >= max) { printf("  (NB text too long: %d)\n", r.value); return -1; }
    int n = r.value;
    r = nb_interp_call(p, "oc_output", NULL, 0, &o);
    size_t got = 0;
    nb_program_mem_read(p, (uint32_t)r.value, (uint8_t*)out, (size_t)n, &got);
    out[n] = 0;
    return n;
}

/* FILE.nb arguments; @LIST reads the names from a file (the semihosting
 * command line is too short for all the modules). */
static char** expand_args(int* argc, char** argv) {
    static char* out[4096];
    int n = 0;
    for (int i = 0; i < *argc && n < 4095; i++) {
        if (argv[i][0] != '@') { out[n++] = argv[i]; continue; }
        char* t = slurp(argv[i] + 1);
        if (!t) continue;
        for (char* p = strtok(t, " \n"); p && n < 4095; p = strtok(NULL, " \n"))
            out[n++] = p;
    }
    out[n] = NULL;
    *argc = n;
    return out;
}

int main(int argc, char** argv) {
    argv = expand_args(&argc, argv);
    if (argc < 4) {
        printf("usage: nativediff SHELL_HOST.C GENESIS_OPCODE.NB FILE.nb...\n");
        return 2;
    }
    /* C files (the shell's and the host modules' tables) give the host
     * functions' signatures */
    while (argc > 3 && strlen(argv[1]) > 2 && !strcmp(argv[1] + strlen(argv[1]) - 2, ".c")) {
        read_host_sigs(argv[1]);
        argv++; argc--;
    }
    /* first pass: every module's exported functions are callable */
    for (int i = 1; i < argc; i++) {
        char* t = slurp(argv[i]);
        if (!t) continue;
        nb_module* m = nb_parse(t, argv[i]);
        if (m && !nb_module_error_count(m))
            for (int k = 0; k < nb_module_func_count(m); k++) {
                const nb_func* f = nb_module_func(m, k);
                if (f && f->exported) sig_add(f->name, f->n_params, f->ret != NB_T_NONE);
            }
        if (m) nb_free(m);
        free(t);
    }
    char* oc_text = slurp(argv[1]);
    if (!oc_text || load_compiler(oc_text) != 0) {
        printf("cannot load the Opcode compiler as native code\n");
        return 1;
    }
    static char src[65536], nb[262144];
    printf("native compiler vs interpreter:\n");
    for (int i = 2; i < argc; i++) {
        char* t = slurp(argv[i]);
        if (!t) { printf("  cannot read %s\n", argv[i]); g_fail++; continue; }
        const char* base = strrchr(argv[i], '/');
        base = base ? base + 1 : argv[i];
        if (strstr(t, "// format: opcode")) {
            if (read_block(t, "source", src, sizeof src) < 0 ||
                opcode_compile(src, nb, sizeof nb) < 0) {
                printf("  %-28s skipped: does not compile\n", base);
            } else test_module(base, nb);
        } else if (!strstr(t, "// format:") || strstr(t, "// format: nb")) {
            test_module(base, t);
        }
        free(t);
    }
    printf("nativediff: %d modules, %d/%d functions native, %d calls (%d trapped), "
           "%lld instructions, %d mismatches\n",
           g_modules, g_funcs_native, g_funcs, g_calls, g_traps, g_insns, g_fail);
    return g_fail ? 1 : 0;
}
