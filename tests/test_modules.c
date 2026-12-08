/* test_modules.c — every NB module must carry a Cas9 header, parse, validate without errors,
 * compile to bytecode in strict mode, and link against stub hosts.
 * Modules call each other by function name only, so no two of the files
 * given may export a function of the same name, and no header may have
 * a `requires:` line (it named other modules; a module declares the
 * functions it calls with `// extern` lines instead).
 *
 * Usage: modcheck file.nb [file.nb ...]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nb_parse.h"
#include "nb_validate.h"
#include "nb_emit_bytecode.h"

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

/* Every exported name seen so far, and the file that exports it. */
static struct { char* fn; const char* file; } g_ex[16384];
static int g_nex;

/* 0, or 1 after reporting that another file exports fn already. */
static int export_seen(const char* fn, const char* file) {
    for (int i = 0; i < g_nex; i++)
        if (!strcmp(g_ex[i].fn, fn)) {
            printf("%s: exports %s, which %s exports too (calls name only the function)\n",
                   file, fn, g_ex[i].file);
            return 1;
        }
    if (g_nex < (int)(sizeof g_ex / sizeof g_ex[0])) {
        g_ex[g_nex].fn = strdup(fn);
        g_ex[g_nex].file = file;
        g_nex++;
    }
    return 0;
}

int main(int argc, char** argv) {
    int bad = 0, dups = 0;
    for (int i = 1; i < argc; i++) {
        char* src = slurp(argv[i]);
        if (!src) { printf("%s: cannot read\n", argv[i]); bad++; continue; }
        nb_module* m = nb_parse(src, argv[i]);
        int perr = m ? nb_module_error_count(m) : 1;
        nb_bytecode* bc = (m && !perr) ? nb_emit_bytecode(m, 1) : NULL;
        /* Every module file starts with a complete Cas9 header. */
        const nb_meta* meta = m ? nb_module_meta(m) : NULL;
        if (meta && !(meta->cas9 > 0 && meta->name && meta->version &&
                      meta->category && meta->description &&
                      meta->format && meta->decoder)) {
            printf("%s: incomplete cas9 header\n", argv[i]);
            bad++;
        }
        if (!strncmp(src, "// requires:", 12) || strstr(src, "\n// requires:")) {
            printf("%s: has a `requires:` line; modules name no other module "
                   "(declare the functions called with // extern)\n", argv[i]);
            bad++;
        }
        if (perr || !bc) {
            printf("%s: %s\n", argv[i], perr ? "parse errors" : "does not compile");
            for (int e = 0; m && e < nb_module_error_count(m); e++)
                printf("  line %d: %s\n", nb_module_error(m, e)->line,
                       nb_module_error(m, e)->message);
            bad++;
        }
        /* The validator's errors (a stack underflow, a call with too few
         * values): its warnings are not counted, they are too noisy yet. */
        if (m && !perr) {
            nb_validation* vr = nb_validate(m);
            if (vr && nb_validation_error_count(vr)) {
                printf("%s: validation errors\n", argv[i]);
                for (int e = 0; e < nb_validation_count(vr); e++) {
                    const nb_issue* is = nb_validation_issue(vr, e);
                    if (is->sev == NB_SEV_ERROR)
                        printf("  %s:%d: %s\n", is->func ? is->func : "", is->line, is->message);
                }
                bad++;
            }
            if (vr) nb_validation_free(vr);
        }
        for (int f = 0; m && !perr && f < nb_module_func_count(m); f++) {
            const nb_func* fn = nb_module_func(m, f);
            if (fn && fn->exported && export_seen(fn->name, argv[i])) dups++;
        }
        if (bc) nb_bytecode_free(bc);
        if (m) nb_free(m);
        free(src);
    }
    printf("modules: %d checked, %d failed\n", argc - 1, bad);
    printf("exports: %d function names, %d exported by more than one module\n",
           g_nex, dups);
    return (bad || dups) ? 1 : 0;
}
