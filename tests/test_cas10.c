/* test_cas10.c — every module file's Cas10 footer carries the shared
 * parameters, all of them and in their order, before its own.
 *
 * The shared parameters are the data block `defaults` of the first file
 * given (modules/shell/cas10.nb), one "key: value" line each. Each file's
 * footer (that one's too) must start with
 * exactly those keys in that order; after them come the module's own
 * keys, none of them shared, none twice, and not the old name `body`.
 * tools/cas10_align.py writes the files so.
 *
 * Usage: cas10check modules/shell/cas10.nb file.nb [file.nb ...]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KEYS_MAX 128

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

/* The keys of the footer (the last line that starts "// cas10:"), in
 * order. Returns how many, -1 if there is no footer. */
static int footer_keys(const char* src, char keys[][24]) {
    const char* foot = NULL;
    for (const char* q = src; (q = strstr(q, "// cas10:")) != NULL; q += 9)
        if (q == src || q[-1] == '\n') foot = q;
    if (!foot) return -1;
    int n = 0;
    const char* p = strchr(foot, '\n');
    while (p && *++p) {
        const char* eol = strchr(p, '\n');
        if (p[0] == '/' && p[1] == '/') {
            const char* k = p + 2;
            while (*k == ' ') k++;
            const char* c = k;
            while (*c && *c != ':' && *c != '\n' && *c != ' ') c++;
            if (*c == ':' && c > k && c - k < 24 && n < KEYS_MAX) {
                memcpy(keys[n], k, (size_t)(c - k));
                keys[n][c - k] = 0;
                n++;
            }
        }
        p = eol;
    }
    return n;
}

/* The keys of the data block `defaults`: "//| key: value" lines. */
static int defaults_keys(const char* src, char keys[][24]) {
    const char* p = strstr(src, "\n// data defaults\n");
    if (!p) return -1;
    p = strchr(p + 1, '\n') + 1;
    int n = 0;
    while (!strncmp(p, "//|", 3)) {
        const char* k = p + 3;
        while (*k == ' ') k++;
        const char* c = k;
        while (*c && *c != ':' && *c != '\n') c++;
        if (*c == ':' && c > k && c - k < 24 && n < KEYS_MAX) {
            memcpy(keys[n], k, (size_t)(c - k));
            keys[n][c - k] = 0;
            n++;
        }
        const char* e = strchr(p, '\n');
        if (!e) break;
        p = e + 1;
    }
    return n;
}

int main(int argc, char** argv) {
    static char shared[KEYS_MAX][24], keys[KEYS_MAX][24];
    if (argc < 2) { printf("usage: cas10check cas10.nb file.nb...\n"); return 2; }
    char* s = slurp(argv[1]);
    int ns = s ? defaults_keys(s, shared) : -1;
    free(s);
    if (ns <= 0) { printf("%s: no shared parameters\n", argv[1]); return 1; }
    int bad = 0;
    for (int i = 1; i < argc; i++) {
        char* src = slurp(argv[i]);
        if (!src) { printf("%s: cannot read\n", argv[i]); bad++; continue; }
        int n = footer_keys(src, keys);
        free(src);
        const char* why = NULL;
        char where[64] = "";
        if (n < 0) why = "has no Cas10 footer";
        for (int k = 0; !why && k < ns; k++)
            if (k >= n || strcmp(keys[k], shared[k])) {
                why = "lacks a shared parameter or has it out of order, at";
                snprintf(where, sizeof where, " %s (expected %s)", k < n ? keys[k] : "the end", shared[k]);
            }
        for (int k = ns; !why && k < n; k++) {
            int again = !strcmp(keys[k], "body");
            for (int j = 0; j < k && !again; j++) again = !strcmp(keys[j], keys[k]);
            if (again) {
                why = "has a parameter twice, or the old name body:";
                snprintf(where, sizeof where, " %s", keys[k]);
            }
        }
        if (why) {
            printf("%s: footer %s%s (tools/cas10_align.py fixes it)\n", argv[i], why, where);
            bad++;
        }
    }
    printf("cas10: %d files, %d shared parameters, %d not aligned\n", argc - 1, ns, bad);
    return bad ? 1 : 0;
}
