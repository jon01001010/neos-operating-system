/* nbparse_native.c — wraps nb_parse.c + nb_emit_bytecode.c as a CLI.
 *
 * Usage:
 *   nbparse_native <file.nb>
 *
 * Reads the .nb source, runs it through the kernel's parser and bytecode
 * emitter, prints JSON matching nbasm.js's output format.
 *
 * This is the on-device parser, lifted out of the kernel and packaged
 * as a native binary so the off-device test suite can compare nbasm.js's
 * output byte-for-byte against the real kernel parser.
 *
 * Catches parser drift the moment it appears.
 */

#include "nb_parse.h"
#include "nb_emit_bytecode.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char* read_file(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "cannot open %s\n", path);
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char* buf = (char*)malloc(n + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, n, f);
    buf[got] = '\0';
    fclose(f);
    return buf;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: nbparse_native <file.nb>\n");
        return 2;
    }
    char* src = read_file(argv[1]);
    if (!src) return 1;

    nb_module* m = nb_parse(src, argv[1]);
    if (!m) {
        fprintf(stderr, "parse returned NULL\n");
        free(src);
        return 1;
    }

    int errcount = nb_module_error_count(m);
    if (errcount > 0) {
        for (int i = 0; i < errcount; i++) {
            const nb_error* e = nb_module_error(m, i);
            fprintf(stderr, "parse error: line %d: %s\n", e->line, e->message);
        }
        /* Continue anyway — match nbasm.js permissive behavior */
    }

    nb_bytecode* bc = nb_emit_bytecode(m, /*strict=*/0);
    if (!bc) {
        fprintf(stderr, "emit returned NULL\n");
        free(src);
        return 1;
    }

    char* json = nb_bytecode_to_json(bc);
    if (!json) {
        fprintf(stderr, "to_json returned NULL\n");
        nb_bytecode_free(bc);
        free(src);
        return 1;
    }

    fputs(json, stdout);
    fputc('\n', stdout);

    free(json);
    nb_bytecode_free(bc);
    /* nb_module_free not in public API; we let process exit reclaim. */
    free(src);
    return 0;
}
