/* test_exportscan: the lazy load's export scan (shell/export_scan.h) finds
 * exactly the exported functions nb_parse finds, with the same number of
 * arguments and the same "returns", in every module given. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nb_parse.h"
#include "../shell/export_scan.h"

int main(int argc, char** argv) {
    int bad = 0, files = 0, fns = 0;
    for (int i = 1; i < argc; i++) {
        FILE* f = fopen(argv[i], "rb");
        if (!f) { printf("exportscan: cannot open %s\n", argv[i]); return 1; }
        fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f);
        char* s = malloc((size_t)n + 1);
        if (fread(s, 1, (size_t)n, f) != (size_t)n) { fclose(f); return 1; }
        s[n] = 0; fclose(f);
        nb_module* m = nb_parse(s, argv[i]);
        export_fn* e = NULL;
        int ne = export_scan(s, &e);
        files++;
        int k = 0;
        for (int j = 0; m && j < nb_module_func_count(m); j++) {
            const nb_func* fn = nb_module_func(m, j);
            if (!fn->exported) continue;
            while (k < ne && !e[k].exported) k++;
            int ret = fn->ret != NB_T_NONE;
            if (k >= ne || (int)strlen(fn->name) != e[k].name_len ||
                memcmp(fn->name, e[k].name, (size_t)e[k].name_len) ||
                fn->n_params != e[k].n_params || ret != e[k].returns) {
                printf("exportscan: %s: %s differs (parse %d args%s; scan %.*s %d args%s)\n",
                       argv[i], fn->name, fn->n_params, ret ? " returns" : "",
                       k < ne ? e[k].name_len : 0, k < ne ? e[k].name : "",
                       k < ne ? e[k].n_params : 0, k < ne && e[k].returns ? " returns" : "");
                bad++;
                break;
            }
            k++; fns++;
        }
        while (k < ne && !e[k].exported) k++;
        if (k < ne) { printf("exportscan: %s: scan found more exports (%.*s)\n", argv[i], e[k].name_len, e[k].name); bad++; }
        free(e); nb_free(m); free(s);
    }
    printf("exportscan: %d modules, %d exported functions, %d differ\n", files, fns, bad);
    return bad != 0;
}
