/* closure_shim.c — pipeline-land stand-in for host_call_by_name.
 *
 * On the real NEos substrate, host_call_by_name dispatches via the
 * kernel function registry — looking up name_hash, finding the bound
 * C/NB function, and invoking it.
 *
 * Off-device, programs register their closure-receiver functions at
 * startup. Each gets the FNV-1a hash of its name as an index, and a
 * function pointer.
 *
 * Convention (v1.6):
 *   register_closure(name, fn) — call once per closure name at startup
 *   host_call_by_name(hash, a0, a1, env) → i32
 *     Looks up the function bound to `hash` and calls it as
 *     `fn(a0, a1, env)`. Return value is i32.
 *
 * Up to 2 user args + env_addr. Closures with no captures pass env=0.
 * Closures with only 1 user arg ignore a1.
 */
#include <stdint.h>
#include <string.h>

#define MAX_CLOSURES  256

typedef int (*closure_fn)(int a0, int a1, int env);

static struct {
    int          name_hash;
    closure_fn   fn;
} g_table[MAX_CLOSURES];
static int g_count = 0;

/* FNV-1a hash of a null-terminated string. Must match what the .nb
 * uses to hash names at emit time. */
static int fnv1a(const char *s) {
    unsigned int h = 2166136261u;
    while (*s) {
        h ^= (unsigned char)*s++;
        h *= 16777619u;
    }
    return (int)h;
}

void register_closure(const char *name, closure_fn fn) {
    if (g_count >= MAX_CLOSURES) return;
    g_table[g_count].name_hash = fnv1a(name);
    g_table[g_count].fn        = fn;
    g_count++;
}

int host_call_by_name(int name_hash, int a0, int a1, int env) {
    for (int i = 0; i < g_count; i++) {
        if (g_table[i].name_hash == name_hash) {
            return g_table[i].fn(a0, a1, env);
        }
    }
    return 0;     /* not found — return 0 like map_get's missing case */
}
