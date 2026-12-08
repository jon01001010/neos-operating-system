/* gate_core.h: who may call what (the domain rules of "Domains" in
 * kernel.h), in one place, used by the kernel (kernel.c: fn_visible,
 * kernel_provider, pick_domain, kernel_share) and checked by CBMC
 * (tests/cbmc/gate.c, make prove) as it is: the same code, never a copy.
 * The rules (CBMC checks each):
 *   N  a module in domain 0 (nobody) reaches only its own module
 *   D  a module in another domain reaches its own module, its own
 *      domain, and system functions the system shared with it (or with
 *      all); never a third domain's
 *   S  only the system shares; only a system function is shared; never
 *      with 0; the share list stays in its room
 *   P  the system finds a fenced module's function by name only as
 *      <module>_...
 *   R  a new domain is never 0, NONE, ALL, the system's, a module's,
 *      or in any share list: it starts with nothing shared
 *   C  a module outside the system's domain gets at most
 *      K_FOREIGN_BUDGET calls through in any second, whatever its clamp;
 *      a clamped module at most its budget
 *   K  calls nest at most K_MAX_DEPTH deep on a core, the path of calls
 *      in progress stays in its room, and the depth comes back */
#ifndef GATE_CORE_H
#define GATE_CORE_H
#include <stdint.h>

/* Can code in domain d call a function of a module in domain fdom?
 * own: the function is the calling module's own. */
static int gate_visible(uint32_t d, uint32_t sys, int own, uint32_t fdom,
                        int share_all, int n_share, const uint32_t* share) {
    if (d == sys) return 1;
    if (own) return 1;
    if (d == K_DOMAIN_NOBODY) return 0;
    if (fdom == d) return 1;
    if (fdom != sys) return 0;
    if (share_all) return 1;
    for (int i = 0; i < n_share && i < K_SHARE_MAX; i++) if (share[i] == d) return 1;
    return 0;
}

/* P: fn is named <mod>_... */
static int gate_named_for(const char* fn, const char* mod) {
    int i = 0;
    for (; mod[i]; i++) if (fn[i] != mod[i]) return 0;
    return i > 0 && fn[i] == '_';
}

/* S: the system (caller_sys) shares function (a system function when
 * fn_sys) with domain: NONE unshares, ALL shares with all but 0. */
static int gate_share(int caller_sys, int fn_sys, uint8_t* all, uint8_t* n,
                      uint32_t* share, uint32_t domain) {
    if (domain == K_DOMAIN_NOBODY) return K_ERR_BAD_ARGS;
    if (!caller_sys) return K_ERR_REFUSED;
    if (!fn_sys) return K_ERR_BAD_ARGS;
    if (domain == K_DOMAIN_NONE) { *all = 0; *n = 0; return K_OK; }
    if (domain == K_DOMAIN_ALL) { *all = 1; return K_OK; }
    for (int i = 0; i < *n && i < K_SHARE_MAX; i++) if (share[i] == domain) return K_OK;
    if (*n >= K_SHARE_MAX) return K_ERR_OOM;
    share[(*n)++] = domain;
    return K_OK;
}

/* R: may d be a new domain? used(ctx, d): a module is in d, or a
 * function is shared with d. */
static int gate_domain_fresh(uint32_t d, uint32_t sys,
                             int (*used)(void* ctx, uint32_t d), void* ctx) {
    if (d == K_DOMAIN_NOBODY || d == K_DOMAIN_NONE || d == K_DOMAIN_ALL || d == sys)
        return 0;
    return !used(ctx, d);
}

/* Calls per second: one bucket per second, this one and the K_RATE-1
 * before it. */
typedef struct { uint32_t sec; uint32_t n[K_RATE]; } krate;

/* Move the buckets on to second s (the ones passed emptied). */
static void rate_roll(krate* r, uint32_t s) {
    if (s == r->sec) return;
    uint32_t d = s - r->sec;
    if (d > K_RATE) d = K_RATE;
    for (uint32_t i = 1; i <= d; i++) r->n[(r->sec + i) % K_RATE] = 0;
    r->sec = s;
}

/* C: may one more call go out this second? 0 yes, 1 over the foreign
 * budget, 2 over the clamp's own budget. The caller counts it after. */
static int gate_rate(int foreign, int level, int budget, krate* r, uint32_t s) {
    /* Always for a foreign module: with a clamp budget of 1000 or less
     * and level 0 (open) neither check ran before 2026-12-06 (CBMC). */
    if (foreign) {
        rate_roll(r, s);
        if (r->n[s % K_RATE] >= (uint32_t)K_FOREIGN_BUDGET) return 1;
    }
    if (level && budget > 0) {
        rate_roll(r, s);
        if (r->n[s % K_RATE] >= (uint32_t)budget) return 2;
    }
    return 0;
}

/* K: one call deeper on this core; -1 if it would pass K_MAX_DEPTH. */
static int gate_depth_enter(int* depth, void** path, void* e) {
    if (*depth < 0 || *depth >= K_MAX_DEPTH) return -1;
    path[*depth] = e;
    (*depth)++;
    return 0;
}
static void gate_depth_leave(int* depth) { if (*depth > 0) (*depth)--; }
#endif
