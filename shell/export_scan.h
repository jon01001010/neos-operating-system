/* export_scan.h: a module's exported functions without parsing it (lazy
 * load, 2026-12-06). What the kernel needs before a module's first call
 * is each exported function's name, number of arguments and whether it
 * returns; this finds them by the parser's own line rules (nb/nb_parse.c:
 * `//` starts a comment, tokens are split by spaces, `func NAME [-> T]`
 * or `export func NAME [-> T]` starts a function, `param ...` adds an
 * argument to the function started last, a `string` line is not code).
 * tests/test_exportscan.c checks it against nb_parse on every module.
 * Used by shell_host.c; a header so the test includes the same code. */
#ifndef EXPORT_SCAN_H
#define EXPORT_SCAN_H
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char* name; int name_len;   /* points into the text */
    int exported, n_params, returns;
} export_fn;

static int es_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f'; }

/* The first up to 4 tokens of the line [p, e) before any `//`. */
static int es_tokens(const char* p, const char* e, const char** t, int* tl, int max) {
    const char* c = p;
    for (const char* q = p; q + 1 < e; q++) if (q[0] == '/' && q[1] == '/') { e = q; break; }
    int n = 0;
    while (c < e && n < max) {
        while (c < e && es_space(*c)) c++;
        if (c >= e) break;
        t[n] = c;
        while (c < e && !es_space(*c)) c++;
        tl[n] = (int)(c - t[n]);
        n++;
    }
    (void)c;
    return n;
}
static int es_is(const char* t, int l, const char* w) {
    return (int)strlen(w) == l && !memcmp(t, w, (size_t)l);
}

/* Every function in src, in order (*out malloc'd; the caller frees it).
 * Returns how many, or -1 out of memory. */
static int export_scan(const char* src, export_fn** out) {
    int n = 0, cap = 16;
    export_fn* f = (export_fn*)malloc(sizeof(export_fn) * (size_t)cap);
    if (!f) return -1;
    const char* p = src;
    while (*p) {
        const char* e = strchr(p, '\n');
        if (!e) e = p + strlen(p);
        const char* t[4]; int tl[4];
        int nt = es_tokens(p, e, t, tl, 4);
        int is_string = nt >= 1 && es_is(t[0], tl[0], "string");
        int exp = nt >= 2 && es_is(t[0], tl[0], "export") && es_is(t[1], tl[1], "func");
        if (!is_string && nt >= 1 && (exp || es_is(t[0], tl[0], "func"))) {
            int idx = exp ? 2 : 1;
            if (nt > idx) {
                if (n == cap) {
                    cap *= 2;
                    export_fn* g = (export_fn*)realloc(f, sizeof(export_fn) * (size_t)cap);
                    if (!g) { free(f); return -1; }
                    f = g;
                }
                f[n].name = t[idx]; f[n].name_len = tl[idx];
                f[n].exported = exp;
                f[n].n_params = 0;
                f[n].returns = nt > idx + 1 && es_is(t[idx + 1], tl[idx + 1], "->");
                n++;
            }
        } else if (!is_string && nt >= 2 && n > 0 && es_is(t[0], tl[0], "param")) {
            f[n - 1].n_params++;
        }
        p = *e ? e + 1 : e;
    }
    *out = f;
    return n;
}
#endif
