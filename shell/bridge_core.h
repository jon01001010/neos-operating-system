/* bridge_core.h: the copy of text and buffers between modules (the
 * bridge), in one place, used by the shell (shell_host.c: extern_tramp,
 * bridge_prep, bridge_finish) and checked by CBMC (tests/cbmc/bridge.c,
 * make prove) as it is: the same code, never a copy.
 *
 * An extern line declares an argument `str` (text ending in 0), `buf`
 * (bytes; the next argument is its length) or `out` (room the callee
 * writes; the next argument is its length). When the callee is another
 * module, what the argument points at is copied into the callee's bridge
 * region and the argument rewritten to point there; an `out` is copied
 * back to the caller after the call. The rules (CBMC checks each):
 *   W  the callee is written only inside its bridge region
 *   L  a buf/out: the callee is told no more than was placed
 *   Z  a str: a 0 inside what was placed
 *   O  two arguments of one call never overlap
 *   B  an argument reaches the callee pointing into its bridge or
 *      nowhere (BRIDGE_NOWHERE: reading it stops the callee), never as
 *      the caller's address (the callee would read its OWN memory there)
 *   F  the copy back writes the caller only inside its own buffer
 * Memory is reached through two functions the user gives (the shell:
 * nb_runtime_mem_read/write; CBMC: arrays): 0 when all n bytes were
 * read or written, else not 0. */
#ifndef BRIDGE_CORE_H
#define BRIDGE_CORE_H
#include <stdint.h>

#ifndef BRIDGE_BUFS
#define BRIDGE_BUFS 4          /* pointer arguments a call carries */
#endif
#ifndef BRIDGE_MAX
#define BRIDGE_MAX  4096       /* bytes copied for each */
#endif
#define BRIDGE_NOWHERE 0xFFFFFF00u   /* past any module's memory */

typedef int (*bridge_rd)(void* ctx, uint32_t addr, uint8_t* out, uint32_t n);
typedef int (*bridge_wr)(void* ctx, uint32_t addr, const uint8_t* src, uint32_t n);

typedef struct {
    int      n;
    int      arg[BRIDGE_BUFS];
    int      out[BRIDGE_BUFS];      /* 1: copied back after the call */
    uint32_t len[BRIDGE_BUFS];
    uint32_t from[BRIDGE_BUFS];     /* the address in the caller */
    uint32_t dest[BRIDGE_BUFS];     /* the address in the callee; 0 none */
    uint8_t  buf[BRIDGE_BUFS][BRIDGE_MAX];
} bridge_core;

/* Before the call, on the caller's side: what the arguments point at,
 * read from the caller. args[] are the call's arguments (a cut length is
 * lowered in place). Returns 0, or -1: the call is refused (an argument
 * not in the caller's memory, or more than BRIDGE_BUFS of them). *cut is
 * set when something was cut at BRIDGE_MAX. */
static int bridge_collect(bridge_core* j, int32_t* args, int n_params,
                          uint32_t str_mask, uint32_t buf_mask, uint32_t out_mask,
                          bridge_rd rd, void* rctx, int* cut) {
    j->n = 0;
    for (int ai = 0; ai < n_params && ai < 32; ai++) {
        int is_buf = (buf_mask >> ai) & 1;
        int is_out = (out_mask >> ai) & 1;
        int str_cut = 0;
        if (!is_buf && !is_out && !((str_mask >> ai) & 1)) continue;
        /* A buf/out with no length or a length of 0 or less: nothing to
         * read, nothing handed over. */
        if ((is_buf || is_out) && (ai + 1 >= n_params || args[ai + 1] <= 0)) continue;
        /* A pointer argument past the ones a call carries: refused. */
        if (j->n >= BRIDGE_BUFS) return -1;
        uint32_t addr = (uint32_t)args[ai];
        uint32_t len;
        if (is_buf || is_out) {
            int32_t nlen = args[ai + 1];
            if (nlen > BRIDGE_MAX) {
                /* The callee is told what came, never the length it did
                 * not get (it would read or write past it, into what
                 * other calls left in its bridge). */
                *cut = 1;
                nlen = BRIDGE_MAX;
                args[ai + 1] = nlen;
            }
            len = (uint32_t)nlen;
        } else {
            /* Text: up to its 0, at most BRIDGE_MAX. */
            int ended = 0;              /* a 0 really read */
            len = 0;
            while (len < BRIDGE_MAX) {
                uint8_t byte = 1;
                if (rd(rctx, addr + len, &byte, 1) != 0) break;
                len++;
                if (byte == 0) { ended = 1; break; }
            }
            /* Not one byte readable: not the caller's memory (B). */
            if (len == 0) return -1;
            /* No 0 (cut, or the caller's memory ended): one is put at
             * the last byte (Z). */
            if (!ended) str_cut = 1;
        }
        if (!is_out && rd(rctx, addr, j->buf[j->n], len) != 0) return -1;
        if (str_cut) { j->buf[j->n][len - 1] = 0; *cut = 1; }
        j->arg[j->n] = ai;
        j->out[j->n] = is_out;
        j->len[j->n] = len;
        j->from[j->n] = addr;
        j->dest[j->n] = 0;
        j->n++;
    }
    return 0;
}

/* Before the call, on the callee's side: the arguments placed in its
 * bridge [base, top), from *hwm (where the last call left off), all
 * together (O): if they do not fit from *hwm they start at base. A
 * callee with no bridge (has_bridge 0), or a write that fails: that
 * argument points nowhere (B). */
static void bridge_put(bridge_core* j, int32_t* args, int n_args, int has_bridge,
                       uint32_t* hwm, uint32_t base, uint32_t top,
                       bridge_wr wr, void* wctx) {
    if (!has_bridge) {
        for (int b = 0; b < j->n; b++)
            if (j->arg[b] < n_args) args[j->arg[b]] = (int32_t)BRIDGE_NOWHERE;
        return;
    }
    uint32_t total = 0;
    for (int b = 0; b < j->n; b++) total += j->len[b];
    if (*hwm < base || *hwm > top || total > top - *hwm) *hwm = base;
    for (int b = 0; b < j->n; b++) {
        if (j->arg[b] >= n_args) continue;
        uint32_t n = j->len[b], dest = *hwm;
        int bad;
        if (!j->out[b]) bad = wr(wctx, dest, j->buf[b], n) != 0;
        else {
            /* Room for the callee, cleared first: else it would hand
             * back what an earlier caller left in this spot. */
            static const uint8_t zeros[BRIDGE_MAX];
            bad = wr(wctx, dest, zeros, n) != 0;
        }
        if (bad) { args[j->arg[b]] = (int32_t)BRIDGE_NOWHERE; continue; }
        *hwm += n;
        j->dest[b] = dest;
        args[j->arg[b]] = (int32_t)dest;
    }
}

/* After the call, on the callee's side: what it wrote in its out
 * buffers, read back. */
static void bridge_take(bridge_core* j, bridge_rd rd, void* rctx) {
    for (int b = 0; b < j->n; b++)
        if (j->out[b] && j->dest[b] && rd(rctx, j->dest[b], j->buf[b], j->len[b]) != 0)
            j->dest[b] = 0;
}

/* After the call, on the caller's side: the out buffers written into the
 * caller's memory, each at most the length the caller gave (F). */
static void bridge_give(const bridge_core* j, bridge_wr wr, void* wctx) {
    for (int b = 0; b < j->n; b++)
        if (j->out[b] && j->dest[b])
            wr(wctx, j->from[b], j->buf[b], j->len[b]);
}

#endif
