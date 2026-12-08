/* nbrun.c - run one NB module the way the kernel loads it (parse, emit
 * strict, link, memory pages from the header, budget), then call every
 * function that takes no parameters (or the one named), interpreted and,
 * on AArch64, also as native code; print both and say if they differ.
 *
 * Usage: nbrun FILE.nb [-f FUNC] [-b BUDGET] [-m MEMBASE] [-s STACKCAP]
 *              [-d DEPTH] [-q]
 * Exit: 0 ok, 3 interpreter and native disagree, 1 load failure.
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

static char* slurp(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f);
    char* s = malloc((size_t)n + 1);
    if (s && fread(s, 1, (size_t)n, f) != (size_t)n) { free(s); s = NULL; }
    if (s) s[n] = 0;
    fclose(f);
    return s;
}

/* Host stubs. hostval: () -> i32 pushes 7 (as kernel hosts push their
 * result). hostgrow: (n) -> i32 grows the caller's memory. hostnop: (a). */
static nb_program* g_prog;
static int h_val(void* u, int32_t* st, int* sp) { (void)u; st[(*sp)++] = 7; return 0; }
static int h_grow(void* u, int32_t* st, int* sp) {
    (void)u; int32_t n = st[--(*sp)];
    st[(*sp)++] = nb_program_mem_grow(g_prog, n); return 0; }
static int h_nop(void* u, int32_t* st, int* sp) { (void)u; (void)st; (*sp)--; return 0; }
static const nb_host_binding HOSTS[] = {
    { "hostval", 0, 1, h_val, NULL },
    { "hostgrow", 1, 1, h_grow, NULL },
    { "hostnop", 1, 0, h_nop, NULL },
};

typedef struct { int trapped, returns; int32_t value; int icount; char msg[256];
                 uint64_t memhash; size_t memsz; } res;

static uint64_t fnv(const uint8_t* p, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}

static nb_program* load(const char* src, const char* name, int membase) {
    nb_module* m = nb_parse(src, name);
    if (!m || nb_module_error_count(m) > 0) { nb_free(m); return NULL; }
    nb_bytecode* bc = nb_emit_bytecode(m, 1);
    if (!bc) { nb_free(m); return NULL; }
    nb_program* p = nb_program_link(bc, HOSTS, 3);
    const nb_meta* meta = nb_module_meta(m);
    if (p && meta && meta->memory > 0) nb_program_set_initial_pages(p, meta->memory);
    if (p && membase) nb_program_set_mem_base(p, (uint32_t)membase);
    nb_bytecode_free(bc);
    nb_free(m);
    return p;
}

static res run(nb_program* p, const char* fn, int budget, int scap, int depth) {
    res r; memset(&r, 0, sizeof r);
    nb_interp_opts o; memset(&o, 0, sizeof o);
    o.instructions_max = budget; o.stack_capacity = scap; o.call_depth_max = depth;
    g_prog = p;
    nb_interp_result ir = nb_interp_call(p, fn, NULL, 0, &o);
    r.trapped = ir.trapped; r.returns = ir.returns; r.value = ir.value;
    r.icount = ir.insn_count;
    snprintf(r.msg, sizeof r.msg, "%s", ir.trapped ? o.trap_msg : "");
    /* the whole address space as the module sees it (unheld reads 0) */
    r.memsz = nb_program_mem_size(p);
    uint8_t* all = malloc(r.memsz ? r.memsz : 1);
    size_t got = 0;
    if (all && nb_program_mem_read(p, 0, all, r.memsz, &got) == 0) r.memhash = fnv(all, got);
    free(all);
    return r;
}

static void show(const char* tag, const char* fn, const res* r) {
    printf("%s %s: trapped=%d ret=%d val=%d icount=%d mem=%zu/%016llx msg=\"%s\"\n",
           tag, fn, r->trapped, r->returns, r->value, r->icount, r->memsz,
           (unsigned long long)r->memhash, r->msg);
}

int main(int argc, char** argv) {
    const char* file = NULL; const char* only = NULL;
    int budget = 50000000, membase = 0, scap = 0, depth = 0, quiet = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-f") && i + 1 < argc) only = argv[++i];
        else if (!strcmp(argv[i], "-b") && i + 1 < argc) budget = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-m") && i + 1 < argc) membase = (int)strtoul(argv[++i], 0, 0);
        else if (!strcmp(argv[i], "-s") && i + 1 < argc) scap = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-d") && i + 1 < argc) depth = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-q")) quiet = 1;
        else file = argv[i];
    }
    if (!file) { fprintf(stderr, "usage: nbrun FILE.nb [-f F] [-b N] [-m BASE] [-s CAP] [-d DEPTH]\n"); return 2; }
    char* src = slurp(file);
    if (!src) return 1;
    nb_program* pi = load(src, file, membase);
    if (!pi) { if (!quiet) printf("load failed\n"); free(src); return 1; }
#if NB_HAVE_NATIVE
    nb_program* pn = load(src, file, membase);
    nb_native_info info;
    int nn = nb_program_compile_native(pn, &info);
    if (!quiet) printf("native: %d of %d (%s)\n", nn, info.n_funcs, info.reason);
#endif
    int diff = 0;
    int nf = nb_prog_nfuncs(pi);
    for (int i = 0; i < nf; i++) {
        pfunc* f = &pi->funcs[i];
        if (only ? strcmp(f->name, only) != 0 : f->param_count != 0) continue;
        res a = run(pi, f->name, budget, scap, depth);
        if (!quiet) show("interp", f->name, &a);
#if NB_HAVE_NATIVE
        res b = run(pn, f->name, budget, scap, depth);
        if (!quiet) show("native", f->name, &b);
        if (a.trapped != b.trapped || a.value != b.value || a.returns != b.returns ||
            a.memhash != b.memhash || a.memsz != b.memsz || strcmp(a.msg, b.msg)) {
            printf("DIFF in %s\n", f->name); diff = 1;
            if (quiet) { show("interp", f->name, &a); show("native", f->name, &b); }
        }
#endif
    }
    nb_program_free(pi);
#if NB_HAVE_NATIVE
    nb_program_free(pn);
#endif
    free(src);
    return diff ? 3 : 0;
}
