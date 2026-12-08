/* fuzz.c - mutation fuzzer for the whole NB pipeline:
 *   parse -> validate -> emit(strict=0 and 1) -> link -> interpret.
 *
 * Build with -fsanitize=address,undefined. It reads a corpus of .nb
 * files named on the command line, then repeatedly: picks one, mutates
 * its text, and drives it all the way through, calling every zero-arg
 * function under a small instruction budget and small stacks. Any crash
 * (ASan/UBSan abort) is a finding; the offending input is written to
 * crashes/ by the caller's shell loop (we also print the seed).
 *
 * Deterministic: -r SEED. Count: -n N. Dump the mutated source that
 * triggered the current iteration with NBFUZZ_DUMP=path env (one file,
 * overwritten each iter) so a crash leaves the last input on disk.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"
#include "nb_interp_priv.h"
#include "nb_validate.h"

static int h_val(void* u, int32_t* st, int* sp) { (void)u; st[(*sp)++] = 7; return 0; }
static int h_nop(void* u, int32_t* st, int* sp) { (void)u; (void)st; if (*sp) (*sp)--; return 0; }
static const nb_host_binding HOSTS[] = {
    { "hostval", 0, 1, h_val, NULL },
    { "hostnop", 1, 0, h_nop, NULL },
    { "print", 1, 0, h_nop, NULL },
    { "draw", 4, 0, h_nop, NULL },
};
#define NHOST ((int)(sizeof HOSTS / sizeof HOSTS[0]))

static uint64_t rng_s;
static uint32_t rng(void) {
    rng_s ^= rng_s << 13; rng_s ^= rng_s >> 7; rng_s ^= rng_s << 17;
    return (uint32_t)(rng_s >> 11);
}

static char* slurp(const char* path, size_t* n) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long ln = ftell(f); rewind(f);
    char* s = malloc((size_t)ln + 1);
    if (s && fread(s, 1, (size_t)ln, f) != (size_t)ln) { free(s); s = NULL; }
    if (s) { s[ln] = 0; if (n) *n = (size_t)ln; }
    fclose(f);
    return s;
}

/* A handful of NB tokens the mutator likes to splice in: the ones most
 * able to reach rare interpreter paths. */
static const char* TOKENS[] = {
    "block", "loop", "if", "else", "end", "branch 0", "branch 1",
    "branch -1", "jump 0", "jump 2", "jump -5", "return", "select",
    "push 0", "push 1", "push -1", "push 2147483647", "push -2147483648",
    "load", "store", "load8", "store8", "load16", "store16",
    "fload", "fstore", "mem_grow", "mem_size", "memoff 4",
    "get 0", "set 0", "tee 99", "global_get 0", "global_set 7",
    "add", "sub", "mul", "div", "mod", "div_u", "shl", "shr",
    "call hostval", "call hostnop", "call f", "call missing",
    "dup", "drop", "i2f", "f2i", "fdiv", "\n", "  ",
};
#define NTOK ((int)(sizeof TOKENS / sizeof TOKENS[0]))

/* Produce a mutated copy of src into a malloc'd buffer. */
static char* mutate(const char* src, size_t n, size_t* out_n) {
    size_t cap = n * 2 + 256;
    char* d = malloc(cap);
    if (!d) return NULL;
    size_t di = 0, si = 0;
    int nmut = 1 + (rng() % 6);
    while (si < n) {
        if (di + 64 >= cap) { cap *= 2; char* nd = realloc(d, cap); if (!nd) { free(d); return NULL; } d = nd; }
        if (nmut > 0 && (rng() % 40) == 0) {
            nmut--;
            int op = rng() % 5;
            if (op == 0) { /* splice a token */
                const char* t = TOKENS[rng() % NTOK];
                size_t tl = strlen(t);
                if (di + tl + 2 < cap) { memcpy(d + di, t, tl); di += tl; d[di++] = '\n'; }
                continue;
            } else if (op == 1) { /* skip a byte (deletion) */
                si++; continue;
            } else if (op == 2) { /* flip a byte */
                d[di++] = (char)(src[si] ^ (1 << (rng() % 8))); si++; continue;
            } else if (op == 3) { /* duplicate a run */
                size_t run = 1 + rng() % 8;
                for (size_t k = 0; k < run && si < n && di + 1 < cap; k++) d[di++] = src[si];
                si++; continue;
            } else { /* insert a random digit/char */
                static const char cs[] = "0123456789 \n-xf";
                d[di++] = cs[rng() % (int)(sizeof cs - 1)];
                continue;
            }
        }
        d[di++] = src[si++];
    }
    d[di] = 0;
    if (out_n) *out_n = di;
    return d;
}

static void drive(const char* src, const char* name, int strict) {
    nb_module* m = nb_parse(src, name);
    if (!m) return;
    if (nb_module_error_count(m) == 0) {
        nb_validation* v = nb_validate(m);
        nb_validation_free(v);
        nb_bytecode* bc = nb_emit_bytecode(m, strict);
        if (bc) {
            nb_program* p = nb_program_link(bc, HOSTS, NHOST);
            if (p) {
                const nb_meta* meta = nb_module_meta(m);
                if (meta && meta->memory > 0) nb_program_set_initial_pages(p, meta->memory);
                int nf = nb_prog_nfuncs(p);
                for (int i = 0; i < nf && i < 64; i++) {
                    if (p->funcs[i].param_count != 0) continue;
                    nb_interp_opts o; memset(&o, 0, sizeof o);
                    o.instructions_max = 200000;
                    o.stack_capacity = 256;
                    o.call_depth_max = 64;
                    nb_interp_call(p, p->funcs[i].name, NULL, 0, &o);
                }
                nb_program_free(p);
            }
            nb_bytecode_free(bc);
        }
    }
    nb_free(m);
}

int main(int argc, char** argv) {
    long iters = 200000;
    rng_s = 0x9e3779b97f4a7c15ull;
    char** corpus = NULL; size_t* clen = NULL; int ncorp = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-n") && i + 1 < argc) iters = atol(argv[++i]);
        else if (!strcmp(argv[i], "-r") && i + 1 < argc) rng_s = strtoull(argv[++i], 0, 0) | 1;
        else {
            size_t n; char* s = slurp(argv[i], &n);
            if (s) {
                corpus = realloc(corpus, (ncorp + 1) * sizeof(char*));
                clen = realloc(clen, (ncorp + 1) * sizeof(size_t));
                corpus[ncorp] = s; clen[ncorp] = n; ncorp++;
            }
        }
    }
    if (ncorp == 0) { fprintf(stderr, "no corpus\n"); return 2; }
    const char* dump = getenv("NBFUZZ_DUMP");
    for (long it = 0; it < iters; it++) {
        int ci = rng() % ncorp;
        size_t mn;
        char* mut = mutate(corpus[ci], clen[ci], &mn);
        if (!mut) continue;
        if (dump) { FILE* f = fopen(dump, "wb"); if (f) { fwrite(mut, 1, mn, f); fclose(f); } }
        drive(mut, "fuzz", it & 1);
        free(mut);
        if ((it % 20000) == 0) { fprintf(stderr, "\r%ld", it); fflush(stderr); }
    }
    fprintf(stderr, "\rdone %ld iters, seed base ok\n", iters);
    for (int i = 0; i < ncorp; i++) free(corpus[i]);
    free(corpus); free(clen);
    return 0;
}
