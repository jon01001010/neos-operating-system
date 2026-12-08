/* p40: malloc, free, calloc, realloc (picolibc's nano-malloc over NEos's
 * sbrk, translated into the module) against this computer's C library.
 * The answers are checksums of the data and counts of checks that held,
 * never addresses (those differ). Big blocks go past the first heap
 * region (__heap_base .. __heap_end) into memory.grow's pages. */
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static unsigned fill(unsigned char *p, size_t n, unsigned seed)
{
    unsigned s = 0;
    for (size_t k = 0; k < n; k++) { p[k] = (unsigned char)(seed + k * 13); s = s * 31 + p[k]; }
    return s;
}
static unsigned sum(const unsigned char *p, size_t n)
{
    unsigned s = 0;
    for (size_t k = 0; k < n; k++) s = s * 31 + p[k];
    return s;
}

/* n blocks of sizes 1 .. 200, every other one freed, refilled, all checked */
int many_small(int n)
{
    unsigned char *b[400];
    size_t sz[400];
    unsigned want[400];
    int ok = 0;
    if (n > 400) n = 400;
    for (int i = 0; i < n; i++) {
        sz[i] = (size_t)(i * 37 % 200 + 1);
        b[i] = malloc(sz[i]);
        want[i] = fill(b[i], sz[i], (unsigned)i);
        ok += ((uintptr_t)b[i] & 7) == 0;
    }
    for (int i = 0; i < n; i += 2) free(b[i]);
    for (int i = 0; i < n; i += 2) {
        sz[i] = (size_t)(i * 11 % 300 + 1);
        b[i] = malloc(sz[i]);
        want[i] = fill(b[i], sz[i], (unsigned)i + 1000);
    }
    for (int i = 0; i < n; i++) ok += sum(b[i], sz[i]) == want[i];
    for (int i = n - 1; i >= 0; i--) free(b[i]);
    return ok;
}

/* one big block (kb KB): past the first heap region */
int big(int kb)
{
    size_t n = (size_t)kb * 1024;
    unsigned char *p = malloc(n);
    if (!p) return -1;
    unsigned w = fill(p, n, 7);
    unsigned char *q = malloc(1000);     /* a small one after it */
    fill(q, 1000, 9);
    int r = sum(p, n) == w;
    free(p);
    unsigned char *p2 = malloc(n / 2);   /* fits where the big one was */
    r += p2 != 0;
    if (p2) r += sum(p2, 100) == sum(p2, 100);
    free(p2);
    free(q);
    return r + (int)(w & 0xffff) * 8;
}

/* freed in a mixed order, then one block as big as all of them */
int mixed(int seed)
{
    void *b[64];
    unsigned order[64];
    for (int i = 0; i < 64; i++) { b[i] = malloc((size_t)(16 + i * 8)); memset(b[i], i, (size_t)(16 + i * 8)); order[i] = (unsigned)i; }
    unsigned r = (unsigned)seed;
    for (int i = 63; i > 0; i--) {       /* shuffle the order */
        r = r * 1103515245 + 12345;
        int j = (int)((r >> 16) % (unsigned)(i + 1));
        unsigned t = order[i]; order[i] = order[j]; order[j] = t;
    }
    for (int i = 0; i < 64; i++) free(b[order[i]]);
    unsigned char *all = malloc(64 * 16 + 64 * 63 * 4);
    int ok = all != 0;
    if (all) { fill(all, 64 * 16 + 64 * 63 * 4, 3); ok += sum(all, 50) == sum(all, 50); free(all); }
    return ok;
}

/* realloc: a buffer doubled step by step, its contents kept */
int grow(int steps)
{
    size_t n = 8;
    unsigned char *p = malloc(n);
    fill(p, n, 1);
    unsigned want = sum(p, n);
    void *other = malloc(24);           /* something in the way */
    int ok = 0;
    for (int i = 0; i < steps; i++) {
        unsigned char *q = realloc(p, n * 2);
        if (!q) return -1;
        p = q;
        ok += sum(p, n) == want;
        for (size_t k = n; k < n * 2; k++) p[k] = (unsigned char)(k ^ i);
        n *= 2;
        want = sum(p, n);
    }
    p = realloc(p, 10);                 /* smaller */
    ok += p != 0;
    free(other);
    free(p);
    return ok * 1000 + (int)(want & 0x3ff);
}

/* calloc gives zeros even where a freed block left data */
int zeros(int n)
{
    unsigned char *p = malloc((size_t)n);
    memset(p, 0xFF, (size_t)n);
    free(p);
    unsigned char *q = calloc((size_t)n, 1);
    int z = 0;
    for (int k = 0; k < n; k++) z += q[k] == 0;
    unsigned *r = calloc(100, sizeof *r);
    for (int k = 0; k < 100; k++) z += r[k] == 0;
    free(q);
    free(r);
    return z;
}

/* a linked list of n nodes built, summed, freed (the usual C program) */
struct node { struct node *next; int v; char name[12]; };
int list(int n)
{
    struct node *head = 0;
    for (int i = 0; i < n; i++) {
        struct node *e = malloc(sizeof *e);
        e->v = i * i;
        memcpy(e->name, "node", 5);
        e->next = head;
        head = e;
    }
    int s = 0;
    while (head) { struct node *e = head; s += e->v + e->name[1]; head = e->next; free(e); }
    return s;
}

/* malloc(0), free(NULL), a size too large (kept in `seen`, or clang may
 * leave out an allocation nobody uses and call it a success) */
void *volatile seen[4];
int edges(int x)
{
    void *a = malloc(0);
    free(a);
    free(0);
    seen[0] = malloc((size_t)-1 / 2);
    seen[1] = calloc((size_t)-1 / 4, 8);  /* the multiply overflows */
    seen[2] = realloc(0, 16);
    int r = (seen[0] == 0) + 2 * (seen[1] == 0) + 4 * (seen[2] != 0) + x;
    free(seen[2]);
    return r;
}
