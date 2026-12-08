/* mcount.c: the counting allocator behind mcount.h (built without it).
 * Each block carries its size in a 16-byte head; mc_live and mc_peak are
 * the requested bytes (the allocator's own overhead is not counted). */
#include <stdlib.h>
#include <string.h>
size_t mc_live, mc_peak;
#define HEAD 16
static void note(long d) { mc_live += d; if (mc_live > mc_peak) mc_peak = mc_live; }
void* mc_malloc(size_t n) {
    unsigned char* p = malloc(n + HEAD);
    if (!p) return NULL;
    *(size_t*)p = n; note((long)n);
    return p + HEAD;
}
void* mc_calloc(size_t n, size_t m) {
    void* p = mc_malloc(n * m);
    if (p) memset(p, 0, n * m);
    return p;
}
void mc_free(void* q) {
    if (!q) return;
    unsigned char* p = (unsigned char*)q - HEAD;
    note(-(long)*(size_t*)p);
    free(p);
}
void* mc_realloc(void* q, size_t n) {
    if (!q) return mc_malloc(n);
    unsigned char* p = (unsigned char*)q - HEAD;
    size_t old = *(size_t*)p;
    unsigned char* np = realloc(p, n + HEAD);
    if (!np) return NULL;
    *(size_t*)np = n; note((long)n - (long)old);
    return np + HEAD;
}
char* mc_strdup(const char* s) {
    size_t n = strlen(s) + 1;
    char* d = mc_malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}
char* mc_strndup(const char* s, size_t n) {
    size_t l = strnlen(s, n);
    char* d = mc_malloc(l + 1);
    if (d) { memcpy(d, s, l); d[l] = 0; }
    return d;
}
