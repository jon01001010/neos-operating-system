/* CBMC harness for the call gate's domain rules (kernel/gate_core.h: the
 * code the kernel runs, included here as it is). A few modules and
 * functions in any domains, then any K steps (share, move a module,
 * unload one, make a new domain), then any call: the rules N D S P R of
 * gate_core.h must hold; then calls over a few seconds (rule C) and
 * calls nesting and returning (rule K). Small sizes so CBMC can try every case; the
 * logic does not depend on them. Run by `make prove`.
 * Modelled, not the real code: the kernel's tables (arrays here), its
 * lock, and domain_used (kernel.c: the same two loops over arrays). */
#include <stdint.h>
#define K_OK            0
#define K_ERR_BAD_ARGS -7
#define K_ERR_OOM      -9
#define K_ERR_REFUSED -11
#define K_DOMAIN_NOBODY 0u
#define K_DOMAIN_NONE   0xFFFFFFFFu
#define K_DOMAIN_ALL    0xFFFFFFFEu
#define K_SHARE_MAX 2
#define K_RATE 3
#define K_FOREIGN_BUDGET 2
#define K_MAX_DEPTH 3
#include "../../kernel/gate_core.h"
#define NM 3
#define NF 3
#define K  3
int nondet_int(void); unsigned nondet_uint(void);

static uint32_t sys, dom[NM];
static int live[NM], fmod[NF];
static uint8_t all[NF], nsh[NF];
static uint32_t sh[NF][K_SHARE_MAX];
/* ghost: what the system really shared (successful gate_share calls) */
static int g_all[NF], g_n[NF];
static uint32_t g_d[NF][K];

static int fn_live(int f) { return live[fmod[f]]; }
static int used(void* ctx, uint32_t d) {               /* kernel.c domain_used */
    (void)ctx;
    for (int m = 0; m < NM; m++) if (live[m] && dom[m] == d) return 1;
#ifndef GATE_OLD   /* GATE_OLD: as kernel.c was before 2026-12-06 */
    for (int f = 0; f < NF; f++) if (fn_live(f))
        for (int i = 0; i < nsh[f]; i++) if (sh[f][i] == d) return 1;
#endif
    return 0;
}
static int g_shared(int f, uint32_t d) {
    if (g_all[f]) return 1;
    for (int i = 0; i < g_n[f]; i++) if (g_d[f][i] == d) return 1;
    return 0;
}

int main(void) {
    sys = nondet_uint();
    __CPROVER_assume(sys != K_DOMAIN_NOBODY && sys != K_DOMAIN_NONE && sys != K_DOMAIN_ALL);
    for (int m = 0; m < NM; m++) {
        dom[m] = nondet_uint(); live[m] = 1;
        __CPROVER_assume(dom[m] != K_DOMAIN_NONE && dom[m] != K_DOMAIN_ALL);
    }
    for (int f = 0; f < NF; f++) {                      /* nothing shared at the start */
        fmod[f] = nondet_int(); __CPROVER_assume(fmod[f] >= 0 && fmod[f] < NM);
        all[f] = 0; nsh[f] = 0; g_all[f] = 0; g_n[f] = 0;
    }

    for (int step = 0; step < K; step++) {
        int op = nondet_int();
        int f = nondet_int(), m = nondet_int();
        __CPROVER_assume(f >= 0 && f < NF && m >= 0 && m < NM);
        uint32_t d = nondet_uint();
        if (op == 0) {                                  /* kernel_share */
            if (!fn_live(f)) continue;
            int caller_sys = nondet_int() & 1;
            uint8_t a0 = all[f], n0 = nsh[f];
            int rc = gate_share(caller_sys, dom[fmod[f]] == sys, &all[f], &nsh[f], sh[f], d);
            __CPROVER_assert(nsh[f] <= K_SHARE_MAX, "S: the share list stays in its room");
            if (!caller_sys || dom[fmod[f]] != sys || d == K_DOMAIN_NOBODY)
                __CPROVER_assert(rc != K_OK && all[f] == a0 && nsh[f] == n0,
                                 "S: only the system shares, only a system function, never with 0");
            if (rc == K_OK) {
                if (d == K_DOMAIN_NONE) { g_all[f] = 0; g_n[f] = 0; }
                else if (d == K_DOMAIN_ALL) g_all[f] = 1;
                else g_d[f][g_n[f]++] = d;
            }
        } else if (op == 1) {                           /* kernel_set_domain (the system) */
            __CPROVER_assume(d != K_DOMAIN_NONE && d != K_DOMAIN_ALL);
            if (live[m]) dom[m] = d;
        } else if (op == 2) {                           /* kernel_unregister_module */
            live[m] = 0;
        } else {                                        /* kernel_new_domain */
            if (!gate_domain_fresh(d, sys, used, 0)) continue;
            __CPROVER_assert(d != K_DOMAIN_NOBODY && d != K_DOMAIN_NONE && d != K_DOMAIN_ALL && d != sys,
                             "R: a new domain is not 0, NONE, ALL or the system's");
            for (int j = 0; j < NM; j++)
                __CPROVER_assert(!live[j] || dom[j] != d, "R: a new domain holds no module");
            for (int g = 0; g < NF; g++)
                if (fn_live(g) && dom[fmod[g]] == sys)
                    __CPROVER_assert(gate_visible(d, sys, 0, sys, 0, nsh[g], sh[g]) == 0,
                                     "R: a new domain starts with nothing shared");
        }
    }

    /* any call: module c (or C code, c < 0) calls function f */
    int c = nondet_int(), f = nondet_int();
    __CPROVER_assume(c >= -1 && c < NM && f >= 0 && f < NF);
    if (c >= 0) __CPROVER_assume(live[c]);
    __CPROVER_assume(fn_live(f));
    uint32_t dc = c < 0 ? sys : dom[c];
    int own = c >= 0 && fmod[f] == c;
    uint32_t fd = dom[fmod[f]];
    int v = gate_visible(dc, sys, own, fd, all[f], nsh[f], sh[f]);
    if (dc == sys) __CPROVER_assert(v, "the system reaches every function");
    if (dc == K_DOMAIN_NOBODY)
        __CPROVER_assert(!v || own, "N: domain 0 reaches only its own module");
    if (dc != sys && dc != K_DOMAIN_NOBODY && v && !own) {
        __CPROVER_assert(fd == dc || fd == sys, "D: never a third domain's function");
        if (fd != dc) __CPROVER_assert(g_shared(f, dc), "D: a system function only when the system shared it");
    }

    /* P: names */
    char fn[4], mod[3];
    for (int i = 0; i < 4; i++) fn[i] = (char)nondet_int();
    for (int i = 0; i < 3; i++) mod[i] = (char)nondet_int();
    fn[3] = 0; mod[2] = 0;
    if (gate_named_for(fn, mod)) {
        int ml = 0; while (mod[ml]) ml++;
        __CPROVER_assert(ml > 0, "P: a module has a name");
        for (int i = 0; i < ml; i++) __CPROVER_assert(fn[i] == mod[i], "P: starts with the module's name");
        __CPROVER_assert(fn[ml] == '_', "P: then _");
    }

    /* C: calls at seconds that only go forward; the clamp may change
     * between them (the guard, the terminal's clamp). account() counts a
     * call that went through. */
    static krate r;
    int foreign = nondet_int() & 1;
    uint32_t sec = nondet_uint(), got = 0;
    r.sec = sec;
    for (int i = 0; i < K_RATE; i++) r.n[i] = 0;
    for (int i = 0; i < 5; i++) {
        uint32_t s2 = sec + (nondet_uint() & 7);
        __CPROVER_assume(s2 >= sec);
        if (s2 != sec) got = 0;
        sec = s2;
        int level = nondet_int(), budget = nondet_int();
        __CPROVER_assume(level >= 0 && level <= 3 && budget >= 0);
        if (gate_rate(foreign, level, budget, &r, sec) == 0) {
            rate_roll(&r, sec);
            r.n[sec % K_RATE]++;
            got++;
            if (foreign) __CPROVER_assert(got <= K_FOREIGN_BUDGET, "C: a foreign module at most K_FOREIGN_BUDGET calls a second");
            if (level && budget > 0) __CPROVER_assert(got <= (uint32_t)budget, "C: a clamped module at most its budget this second");
        }
    }

    /* K: calls entering and leaving on one core */
    int depth = 0, open = 0;
    void* path[K_MAX_DEPTH];
    for (int i = 0; i < 6; i++) {
        if (nondet_int() & 1) {
            if (gate_depth_enter(&depth, path, (void*)&r) == 0) open++;
            else __CPROVER_assert(open == K_MAX_DEPTH, "K: refused only when full");
        } else if (open > 0) { gate_depth_leave(&depth); open--; }
        __CPROVER_assert(depth == open && depth <= K_MAX_DEPTH, "K: depth counted right, never past the most");
    }
    return 0;
}
