/* memstatic.c: what loading each module costs, measured on this computer
 * through the same parser, bytecode emitter and linker the shell uses
 * (nb/), every allocation counted (mcount.h). No module runs: what a
 * module's memory holds once it runs is measured on the devices (the
 * NEOS_MEM_TRACE build, shell/shell_memtrace.h). tools/memuse/run.sh
 * builds and runs it; tools/memuse/report.py joins the two.
 *
 * One line per file (tab-separated, a header line first):
 *   file      the path given
 *   name      the module's name (its header)
 *   bytes     the file's size
 *   header    the comment lines before the code (what a parked module
 *             with its file on the card keeps of its text)
 *   blocks    the text of its data blocks (the "//| " lines, without the
 *             marks: what the shell holds apart, unless one is over 64 KB)
 *   footer    the cas10 footer, from "// cas10:" to the end
 *   parse_pk  the most bytes the parser held at once
 *   parsed    the parsed module (kept until the program is linked)
 *   bcode     the bytecode
 *   load_pk   the most bytes held at once from the start of parsing to
 *             the linked program, before the parsed module and bytecode
 *             are freed (the shell frees them right after: ramload step 2)
 *   program   the linked program that stays (functions' bytecode, the
 *             data segments' copy, globals; not its memory pages)
 *   pages     declared memory pages (`memory:`; 1 when absent)
 *   strings   bytes of string constants (data segments) copied into its
 *             memory at the fixed place pages*64K - 24K
 *   const_max the largest `const NAME N` below pages*64K: a fixed address
 *             the module uses, most likely (a hint: a const can be a
 *             count or a size as well)
 *   funcs     functions, exports */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"

extern size_t mc_live, mc_peak;

static char* slurp(const char* path, long* n) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *n = ftell(f);
    rewind(f);
    char* s = malloc((size_t)*n + 1);
    if (s && fread(s, 1, (size_t)*n, f) != (size_t)*n) { free(s); s = NULL; }
    if (s) s[*n] = 0;
    fclose(f);
    return s;
}

static int dummy_host(void* u, int32_t* st, int* sp) { (void)u; (void)st; (void)sp; return 0; }

/* the comment lines before the first code line (shell_host.c header_length) */
static size_t header_len(const char* src) {
    const char* p = src;
    while (*p) {
        const char* eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        const char* q = p;
        while (*q == ' ' || *q == '\t') q++;
        if (len && !(q[0] == '/' && q[1] == '/') && q < p + len) break;
        p = eol ? eol + 1 : p + len;
    }
    return (size_t)(p - src);
}

int main(int argc, char** argv) {
    printf("file\tname\tbytes\theader\tblocks\tfooter\tparse_pk\tparsed\tbcode\tload_pk\tprogram\t"
           "pages\tstrings\tconst_max\tfuncs\texports\n");
    for (int i = 1; i < argc; i++) {
        long n = 0;
        char* src = slurp(argv[i], &n);
        if (!src) { fprintf(stderr, "%s: cannot read\n", argv[i]); continue; }
        size_t hdr = header_len(src), blk = 0, foot = 0;
        for (const char* q = src; (q = strstr(q, "// cas10:")) != NULL; q += 9)
            if (q == src || q[-1] == '\n') foot = (size_t)(src + n - q);
        for (const char* q = src; (q = strstr(q, "\n//|")) != NULL; q += 4) {
            const char* e = strchr(q + 1, '\n');
            size_t l = e ? (size_t)(e - q - 1) : strlen(q + 1);
            blk += l > 4 ? l - 4 + 1 : 1;
        }

        size_t base = mc_live;
        mc_peak = base;
        nb_module* m = nb_parse(src, argv[i]);
        size_t parse_pk = mc_peak - base, parsed = mc_live - base;
        if (!m || nb_module_error_count(m)) {
            fprintf(stderr, "%s: parse errors\n", argv[i]);
            if (m) nb_free(m);
            free(src);
            continue;
        }
        const nb_meta* meta = nb_module_meta(m);
        char name[64];
        snprintf(name, sizeof name, "%s", meta && meta->name ? meta->name : "?");
        int pages = meta && meta->memory > 0 ? meta->memory : 1;
        nb_bytecode* bc = nb_emit_bytecode(m, 1);
        size_t bcode = mc_live - base - parsed;
        if (!bc) { fprintf(stderr, "%s: no bytecode\n", argv[i]); nb_free(m); free(src); continue; }

        /* every call that is not to one of its own functions is a host or
         * another module's function: a stand-in for each */
        nb_host_binding hb[1024];
        int nhb = 0;
        int nf = nb_bytecode_func_count(bc);
        for (int f = 0; f < nf; f++) {
            const nb_emitted_func* ef = nb_bytecode_func(bc, f);
            for (int c = 0; c < ef->n_call_sites; c++) {
                const char* t = ef->call_targets[c];
                if (nb_bytecode_find(bc, t)) continue;
                int seen = 0;
                for (int h = 0; h < nhb; h++) if (!strcmp(hb[h].name, t)) { seen = 1; break; }
                if (seen || nhb >= 1024) continue;
                hb[nhb].name = t; hb[nhb].n_params = 0; hb[nhb].returns = 0;
                hb[nhb].fn = dummy_host; hb[nhb].user = NULL;
                nhb++;
            }
        }
        size_t strings = 0;
        for (int d = 0; d < nb_bytecode_data_count(bc); d++) {
            uint32_t off; const unsigned char* b; int len;
            if (nb_bytecode_data(bc, d, &off, &b, &len) == 0 || 1) strings += (size_t)(len > 0 ? len : 0);
        }
        nb_program* p = nb_program_link(bc, hb, nhb);
        size_t load_pk = mc_peak - base - (p ? nb_program_mem_held(p) : 0);
        nb_bytecode_free(bc);
        int exports = 0;
        for (int f = 0; f < nb_module_func_count(m); f++)
            if (nb_module_func(m, f)->exported) exports++;
        int funcs = nb_module_func_count(m);
        nb_free(m);
        size_t program = mc_live - base - (p ? nb_program_mem_held(p) : 0);

        long const_max = -1;
        long lim = (long)pages * 65536L;
        for (const char* q = src; (q = strstr(q, "\nconst ")) != NULL; q += 7) {
            const char* r = q + 7;
            while (*r && *r != ' ' && *r != '\n') r++;
            while (*r == ' ') r++;
            char* end;
            long v = strtol(r, &end, 0);
            if (end != r && v < lim && v > const_max) const_max = v;
        }
        printf("%s\t%s\t%ld\t%zu\t%zu\t%zu\t%zu\t%zu\t%zu\t%zu\t%zu\t%d\t%zu\t%ld\t%d\t%d\n",
               argv[i], name, n, hdr, blk, foot, parse_pk, parsed, bcode, load_pk,
               p ? program : 0, pages, strings, const_max, funcs, exports);
        if (p) nb_program_free(p);
        free(src);
    }
    return 0;
}
