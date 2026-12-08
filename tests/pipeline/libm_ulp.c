/* libm_ulp.c LIBM_MUSL.so CALLS: how far musl's libm (and so libm.nb,
 * which equals it bit for bit) is from this computer's own libm (glibc),
 * in units in the last place, for each function on the arguments of
 * CALLS (tests/pipeline/libm_calls.py's `l` lines). A report only: musl
 * and glibc are both within about 1 ulp of the true value for these
 * functions, but not always the same number. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include <dlfcn.h>

static int64_t ord64(double x) { int64_t i; memcpy(&i, &x, 8); return i < 0 ? INT64_MIN - i : i; }
static int32_t ord32(float x) { int32_t i; memcpy(&i, &x, 4); return i < 0 ? INT32_MIN - i : i; }

int main(int argc, char** argv) {
    if (argc < 3) { fprintf(stderr, "usage: libm_ulp LIBM_MUSL.so CALLS\n"); return 2; }
    void* so = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    void* gl = dlopen("libm.so.6", RTLD_NOW | RTLD_LOCAL);
    if (!so || !gl) { printf("%s\n", dlerror()); return 1; }
    FILE* f = fopen(argv[2], "r");
    if (!f) return 1;
    char line[512], fn[64], sig[8], last[64] = "";
    double maxu = 0; long n = 0, same = 0, nanodd = 0;
    printf("musl's libm (= libm.nb) against glibc's, the most ulps apart on these arguments:\n ");
    int col = 0;
    for (int done = 0; !done;) {
        char* got = fgets(line, sizeof line, f);
        int ok = got && sscanf(line, "l %63s %7s", fn, sig) == 2;
        if (!got || (ok && strcmp(fn, last) && last[0])) {
            char item[96];
            snprintf(item, sizeof item, " %s %.0f%s (%ld of %ld same)", last, maxu, nanodd ? " nan!" : "", same, n);
            col += (int)strlen(item);
            if (col > 100) { printf("\n "); col = (int)strlen(item); }
            fputs(item, stdout);
            maxu = 0; n = same = nanodd = 0;
        }
        if (!got) { done = 1; continue; }
        if (!ok) continue;
        snprintf(last, sizeof last, "%s", fn);
        char* p = strstr(line, sig) + strlen(sig);
        uint64_t a[2] = {0};
        for (int k = 0; k < 2 && (p = strstr(p, "bits:")); k++) { a[k] = strtoull(p + 5, &p, 0); }
        void* m = dlsym(so, fn);
        void* g = dlsym(gl, fn);
        if (!m || !g) continue;
        n++;
        double u = 0;
        int nm = 0, ng = 0;
        if (!strcmp(sig, "dd") || !strcmp(sig, "ddd")) {
            double x, y, rm, rg; memcpy(&x, &a[0], 8); memcpy(&y, &a[1], 8);
            if (sig[2]) { rm = ((double (*)(double, double))m)(x, y); rg = ((double (*)(double, double))g)(x, y); }
            else { rm = ((double (*)(double))m)(x); rg = ((double (*)(double))g)(x); }
            nm = isnan(rm); ng = isnan(rg);
            if (!nm && !ng) u = fabs((double)(ord64(rm) - ord64(rg)));
        } else if (!strcmp(sig, "ff") || !strcmp(sig, "fff")) {
            float x, y, rm, rg; uint32_t b0 = (uint32_t)a[0], b1 = (uint32_t)a[1]; memcpy(&x, &b0, 4); memcpy(&y, &b1, 4);
            if (sig[2]) { rm = ((float (*)(float, float))m)(x, y); rg = ((float (*)(float, float))g)(x, y); }
            else { rm = ((float (*)(float))m)(x); rg = ((float (*)(float))g)(x); }
            nm = isnan(rm); ng = isnan(rg);
            if (!nm && !ng) u = fabs((double)(ord32(rm) - ord32(rg)));
        } else if (!strcmp(sig, "id")) {
            double x; memcpy(&x, &a[0], 8);
            u = fabs((double)((int (*)(double))m)(x) - ((int (*)(double))g)(x));
        }
        if (nm != ng) nanodd++;
        if (u == 0 && nm == ng) same++;
        if (u > maxu) maxu = u;
    }
    printf("\n");
    return 0;
}
