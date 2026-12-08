/* CBMC harness for the bridge (shell/bridge_core.h: the code the shell
 * runs, included here as it is). Only the sizes are small so CBMC can
 * try every case: BRIDGE_MAX 4 (4096 on the device), memories of MEM
 * bytes; the logic does not depend on the sizes. Run by `make prove`.
 * The rules (W L Z O B F) are written in bridge_core.h.
 * History: 2026-12-06 the first run of this check found O (a wrap in
 * the middle of a call put one argument on another), B (an argument
 * that could not be copied reached the callee as the caller's address)
 * and Z (a string with no 0); fixed in 94cf305. CBMC 5.95 mis-modelled
 * memcpy here (a counterexample that did not replay as C): the memory
 * model below copies byte by byte. */
#include <stdint.h>
#define BRIDGE_BUFS 4
#define BRIDGE_MAX  4
#include "../../shell/bridge_core.h"
#define MEM 24
#define NP 6
int nondet_int(void); unsigned nondet_uint(void);

static uint8_t caller[MEM], callee[MEM];
static uint32_t bridge_base, bridge_top;
static int checking_w;

static int rd(void* m, uint32_t a, uint8_t* out, uint32_t n) {
    if (a > MEM || n > MEM - a) return -1;           /* out of the module's memory */
    for (uint32_t i = 0; i < n; i++) out[i] = ((uint8_t*)m)[a + i];
    return 0;
}
static int wr(void* m, uint32_t a, const uint8_t* s, uint32_t n) {
    if (a > MEM || n > MEM - a) return -1;
    if (m == callee && checking_w)
        __CPROVER_assert(a >= bridge_base && a + n <= bridge_top, "W: callee written inside its bridge");
    if (m == caller && !checking_w) {}                /* F is checked at the call */
    for (uint32_t i = 0; i < n; i++) ((uint8_t*)m)[a + i] = s[i];
    return 0;
}

int main(void) {
    __CPROVER_havoc_object(caller);
    bridge_top = MEM;
    bridge_base = nondet_uint();          /* the top of the callee, at least BUFS*MAX, maybe more */
    __CPROVER_assume(bridge_base >= 1 && bridge_base <= MEM - BRIDGE_BUFS * BRIDGE_MAX);
    uint32_t hwm = nondet_uint();         /* where earlier calls left it: anything */
    int has_bridge = nondet_int() & 1;

    int n_params = nondet_int(); __CPROVER_assume(n_params >= 0 && n_params <= NP);
    uint32_t str_mask = nondet_uint() & 63, buf_mask = nondet_uint() & 63, out_mask = nondet_uint() & 63;
    __CPROVER_assume((str_mask & buf_mask) == 0 && (str_mask & out_mask) == 0 && (buf_mask & out_mask) == 0);
    /* well-formed extern lines: the argument after a buf/out is its length */
    for (int i = 0; i + 1 < NP; i++)
        if (((buf_mask | out_mask) >> i) & 1) __CPROVER_assume(!(((str_mask | buf_mask | out_mask) >> (i + 1)) & 1));
    int32_t args[NP], orig[NP];
    for (int i = 0; i < NP; i++) orig[i] = args[i] = nondet_int();

    static bridge_core jj;
    int cut = 0;
    if (bridge_collect(&jj, args, n_params, str_mask, buf_mask, out_mask, rd, caller, &cut) != 0)
        return 0;                         /* refused: nothing reaches the callee */
    checking_w = 1;
    bridge_put(&jj, args, n_params, has_bridge, &hwm, bridge_base, bridge_top, wr, callee);
    checking_w = 0;

    /* what the callee sees */
    for (int b = 0; b < jj.n; b++) {
        if (!jj.dest[b]) continue;
        int ai = jj.arg[b];
        if (((buf_mask | out_mask) >> ai) & 1)
            __CPROVER_assert((uint32_t)args[ai + 1] <= jj.len[b], "L: told no more than was placed");
        else {
            int z = 0;
            for (uint32_t k = 0; k < jj.len[b]; k++) if (callee[jj.dest[b] + k] == 0) z = 1;
            __CPROVER_assert(z, "Z: a placed string has its 0");
        }
        for (int c = b + 1; c < jj.n; c++) if (jj.dest[c])
            __CPROVER_assert(jj.dest[b] + jj.len[b] <= jj.dest[c] || jj.dest[c] + jj.len[c] <= jj.dest[b],
                             "O: two arguments of one call do not overlap");
    }
    for (int ai = 0; ai < n_params; ai++) {
        if (!(((str_mask | buf_mask | out_mask) >> ai) & 1)) continue;
        if (((buf_mask | out_mask) >> ai) & 1) { if (ai + 1 >= n_params || orig[ai + 1] <= 0) continue; }
        __CPROVER_assert(((uint32_t)args[ai] >= bridge_base && (uint32_t)args[ai] < bridge_top)
                         || (uint32_t)args[ai] == BRIDGE_NOWHERE,
                         "B: a pointer argument reaches the callee in its bridge or nowhere");
    }
    /* the callee may write anything in its memory; then the copy back */
    __CPROVER_havoc_object(callee);
    bridge_take(&jj, rd, callee);
    for (int b = 0; b < jj.n; b++)
        if (jj.out[b] && jj.dest[b])
            __CPROVER_assert(jj.len[b] <= (uint32_t)orig[jj.arg[b] + 1] && jj.from[b] == (uint32_t)orig[jj.arg[b]],
                             "F: the copy back stays inside the caller's buffer");
    bridge_give(&jj, wr, caller);
    return 0;
}
