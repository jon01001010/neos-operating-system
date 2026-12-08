/* js_runtime.c — minimal host shim for js2nb v0.2 strings.
 *
 * Provides:
 *   host_js_str_intern(int literal_id)  → address of literal bytes
 *   host_js_str_concat_len(la,aa,lb,ab) → length of la+lb concatenation
 *   host_js_str_concat_addr(la,aa,lb,ab)→ address of last concat result
 *   host_js_str_eq(la,aa,lb,ab)         → 1 if equal byte-for-byte else 0
 *
 * Backed by:
 *   - g_pool: a static byte pool for module-load-time interned literals.
 *     Populated once at startup by js_runtime_init(), which a module's
 *     init function is expected to call (or the test harness calls).
 *   - g_heap: a bump allocator for dynamically created strings (concat).
 *
 * No GC. v0.2 leaks heap strings. v0.3 will revisit.
 *
 * Strings are NOT zero-terminated. Length is always carried explicitly
 * as a separate i32. addr+0..addr+len-1 are the bytes.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define POOL_SIZE   65536
#define HEAP_SIZE   1048576
#define MAX_LITS    1024

static char  g_pool[POOL_SIZE];
static int   g_pool_used = 0;

static char  g_heap[HEAP_SIZE];
static int   g_heap_used = 0;

static int   g_lit_offset[MAX_LITS]; // literal_id → offset into g_pool
static int   g_lit_length[MAX_LITS];
static int   g_lit_count = 0;

/* Cache of last concat result so concat_len + concat_addr give the same answer. */
static int g_last_la = -1, g_last_aa = -1, g_last_lb = -1, g_last_ab = -1;
static int g_last_result_len = 0;
static int g_last_result_addr = 0;

/* Test-harness API: register a literal at a known id. Real modules will
 * call something analogous from their init. */
int js_intern_literal(const char *bytes, int len) {
    if (g_lit_count >= MAX_LITS) return -1;
    if (g_pool_used + len > POOL_SIZE) return -1;
    int id = g_lit_count++;
    int off = g_pool_used;
    memcpy(&g_pool[off], bytes, len);
    g_lit_offset[id] = off;
    g_lit_length[id] = len;
    g_pool_used += len;
    return id;
}
int js_lit_len(int id) {
    return (id >= 0 && id < g_lit_count) ? g_lit_length[id] : 0;
}

/* ─── host calls invoked from NB ──────────────────────────────────────── */

int host_js_str_intern(int literal_id) {
    if (literal_id < 0 || literal_id >= g_lit_count) return 0;
    return (int)(uintptr_t)&g_pool[g_lit_offset[literal_id]];
}

static void do_concat(int la, int aa, int lb, int ab) {
    if (la == g_last_la && aa == g_last_aa && lb == g_last_lb && ab == g_last_ab) return;
    int total = la + lb;
    if (g_heap_used + total > HEAP_SIZE) {
        /* Out of heap. v0.2 leaks; v0.3 will GC. For now, return empty. */
        g_last_la = la; g_last_aa = aa; g_last_lb = lb; g_last_ab = ab;
        g_last_result_len = 0;
        g_last_result_addr = (int)(uintptr_t)g_heap;
        return;
    }
    char *dst = &g_heap[g_heap_used];
    if (la > 0) memcpy(dst,        (const void*)(uintptr_t)aa, la);
    if (lb > 0) memcpy(dst + la,   (const void*)(uintptr_t)ab, lb);
    g_heap_used += total;
    g_last_la = la; g_last_aa = aa; g_last_lb = lb; g_last_ab = ab;
    g_last_result_len = total;
    g_last_result_addr = (int)(uintptr_t)dst;
}

int host_js_str_concat_len(int la, int aa, int lb, int ab) {
    do_concat(la, aa, lb, ab);
    return g_last_result_len;
}

int host_js_str_concat_addr(int la, int aa, int lb, int ab) {
    do_concat(la, aa, lb, ab);
    return g_last_result_addr;
}

int host_js_str_eq(int la, int aa, int lb, int ab) {
    if (la != lb) return 0;
    if (la == 0) return 1;
    return memcmp((const void*)(uintptr_t)aa, (const void*)(uintptr_t)ab, la) == 0;
}

/* FNV-1a hash for length-prefixed strings — matches hash.nb's hash_str */
int host_js_str_hash(int la, int aa) {
    unsigned int h = 2166136261u;     /* FNV-1a offset */
    const unsigned char *p = (const unsigned char *)(uintptr_t)aa;
    for (int i = 0; i < la; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return (int)h;
}
