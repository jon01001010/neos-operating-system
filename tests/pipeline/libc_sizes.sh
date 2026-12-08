#!/bin/sh
# tests/pipeline/libc_sizes.sh OUTDIR: what each piece of the C library
# adds to a translated module (NEOS-STATUS.md part 6). A one-function
# program for each piece, translated with c2nb.sh; for each: the C library
# files it pulled in, the NB code lines (instructions, not comments or
# data), the module's bytes without the carried C, and the bytes of the
# carried C library (block libc). The first line (nothing used) is the
# base every module has.
OUT=${1:-build/pipe-sizes}
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$HERE/../.." && pwd)
mkdir -p "$OUT"
piece() {      # NAME INCLUDES BODY
  printf '%s\nint use(int x) { %s }\n' "$2" "$3" >"$OUT/$1.c"
  sh "$ROOT/tools/pipeline/c2nb.sh" -o "$OUT/$1.nb" "$OUT/$1.c" >/dev/null 2>&1 || { echo "$1: failed"; return; }
  f=$(grep -c '^//| ==== ' "$OUT/$1.nb")
  code=$(sed '/^\/\/ data /,/^\/\/ end /d' "$OUT/$1.nb" | grep -v '^ *//' | grep -v '^ *$' | grep -vc '^ *\(param\|local\|string\|global\)')
  nosrc=$(sed '/^\/\/ data \(source\|libc\)/,/^\/\/ end /d' "$OUT/$1.nb" | wc -c)
  lib=$(sed -n '/^\/\/ data libc/,/^\/\/ end libc/p' "$OUT/$1.nb" | wc -c)
  printf '%-22s %3d files %7d code lines %8d bytes NB %8d bytes C carried\n' "$1" "$f" "$code" "$nosrc" "$lib"
}
piece nothing '' 'return x + 1;'
piece strlen '#include <string.h>' 'return (int)strlen((const char *)x);'
piece memcpy '#include <string.h>' 'static char a[64], b[64]; memcpy(a, b + x, x); return a[3];'
piece strstr '#include <string.h>' 'return strstr("hello world", (const char *)x) != 0;'
piece ctype '#include <ctype.h>' 'return isalpha(x) + toupper(x);'
piece strtol '#include <stdlib.h>' 'return (int)strtol((const char *)x, 0, 0);'
piece atoi '#include <stdlib.h>' 'return atoi((const char *)x);'
piece qsort '#include <stdlib.h>' 'static int a[8]; qsort(a, 8, 4, (int (*)(const void *, const void *))x); return a[0];'
piece malloc '#include <stdlib.h>
char *volatile kept;' 'kept = malloc(x); free(kept); return kept != 0;'
piece calloc_realloc '#include <stdlib.h>
char *volatile kept;' 'kept = calloc(x, 2); kept = realloc(kept, 4 * x); free(kept); return kept != 0;'
piece snprintf_d '#include <stdio.h>' 'static char b[32]; return snprintf(b, 32, "%d", x);'
piece snprintf_f '#include <stdio.h>' 'static char b[32]; return snprintf(b, 32, "%f", x / 3.0);'
piece printf '#include <stdio.h>' 'return printf("%d\n", x);'
piece strtod '#include <stdlib.h>' 'return (int)strtod((const char *)x, 0);'
piece frexp '#include <math.h>' 'int e; frexp(x, &e); return e;'
piece pow_libm '#include <math.h>' 'return (int)pow(x, 0.5);'
piece all '#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>' 'char *p = malloc(64); snprintf(p, 64, "%g %s", strtod("1.5", 0) + pow(x, 2), "x"); qsort(p, 4, 1, (int (*)(const void *, const void *))x); int n = (int)strlen(p); free(p); return n;'
