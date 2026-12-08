/* nb_interp_priv.h — the linked program and the execution context,
 * shared by the interpreter (nb_interp.c) and the native compiler
 * (nb_native.c). Not for use outside nb/.
 */
#ifndef NB_INTERP_PRIV_H
#define NB_INTERP_PRIV_H

#include "nb_interp.h"
#include <stddef.h>
#include <stdint.h>

/* Native code: AArch64 only, and not when built with NEOS_NO_NATIVE. */
#if defined(__aarch64__) && !defined(NEOS_NO_NATIVE)
#define NB_HAVE_NATIVE 1
#else
#define NB_HAVE_NATIVE 0
#endif

typedef struct {
    char*          name;
    int            param_count;
    int            local_count;
    int            returns;
    unsigned char* bytecode;     /* owned, with call sites patched */
    size_t         bytecode_len;
    int*           jt_end;       /* jump table, built on the first call */
    int*           jt_else;
    unsigned char* lfloat;       /* per param/local: 1 if declared f32 */
    /* Native code (nb_native.c): entry point, or NULL to interpret. */
    void*          ncode;
    int            nmaxd;        /* most operand-stack slots it uses */
} pfunc;

typedef struct {
    char*       name;
    int         n_params;
    int         returns;
    nb_host_fn  fn;
    void*       user;
} phost;

struct nb_program {
    pfunc*  funcs;   /* vec */
    phost*  hosts;   /* vec */

    /* Linear memory for load/store ops, held in 4 KB granules
     * (NB_GRANULE), grown when an access first reaches past what is
     * held, never past mem_max (the address space: the module's
     * `// memory: N` header, N x 64 KB, and what mem_grow added).
     * Two pieces, so the string constants and the bridge at the top of
     * the declared memory do not make the whole space exist:
     *   low   [0, lo_used) usable (memory; lo_cap bytes allocated, the
     *         rest of them zero), grows upward to hi_lo (or mem_max);
     *   high  [hi_lo, hi_used) usable (hi_mem; up to hi_cap allocated),
     *         the strings and the bridge, grows upward to hi_end.
     * No high piece: hi_lo == hi_end. An access between them, or past
     * hi_end (pages grown later), joins the two into the low piece.
     * Unheld memory reads as zero. The fast check (interpreter and
     * native code) is end <= lo_used; everything else is the slow path
     * (nb_mem_slow). */
    uint8_t* memory;
    size_t   lo_used;
    size_t   lo_cap;
    uint8_t* hi_mem;
    size_t   hi_lo, hi_used, hi_cap, hi_end;
    int64_t  hi_off;            /* (hi_mem - memory) - hi_lo: native code adds it */
    size_t   mem_max;           /* the address space, bytes (pages x 64 KB) */
    size_t   held_most;         /* the most it ever held, bytes */
    int      mem_short;         /* the last slow path failed for want of memory */
    uint32_t hi_hits;           /* native code's accesses of the high piece (NB_HOT_HITS) */
    int      requested_pages;   /* 0 = use default (1) */
    int      max_pages;         /* 0 = NB_MAX_PAGES (nb_program_set_mem_limits) */
    struct nb_mem_pool* pool;   /* shared page budget, or NULL */

    /* Memory base offset, added to every load/store address. */
    uint32_t mem_base;

    /* Module globals (WASM globals), initialised from the bytecode. */
    int32_t* globals;
    int      n_globals;

    /* Data segments, re-applied whenever memory is (re)sized. */
    uint32_t*       data_off;
    unsigned char** data_bytes;
    int*            data_len;
    int             n_data;

    /* Native code of the whole program (one block), or NULL. */
    void*    ncode_mem;
    size_t   ncode_size;
};

/* One top-level call: the operand stack shared by every frame, the
 * call depth and the instruction count. Native code reads the fields
 * at fixed offsets (nb_native.c uses offsetof). */
typedef struct nb_exec {
    nb_program* prog;
    int32_t*    stack;
    int32_t*    stack_end;   /* stack + sp_cap */
    int64_t     ilimit;      /* insn_max, or a huge number when 0 */
    int64_t     icount;      /* instructions executed so far */
    int32_t     depth;
    int32_t     depth_max;
    int         sp;
    int         sp_cap;
    int         insn_max;
    int         limit_hit;   /* the trap was the instruction limit */
    char*       trap_msg;
    size_t      trap_msg_sz;
} nb_exec;

/* The slow path of a memory access of n bytes at addr (an address in
 * the module's space): the host pointer to it, growing what is held
 * when needed, or NULL (past mem_max, or no memory: mem_short set). */
uint8_t* nb_mem_slow(struct nb_program* p, uint32_t addr, uint32_t n);

/* The two pieces made one (0, or -1 with no memory: nothing changed).
 * Native code does it once a module has reached its high piece
 * NB_HOT_HITS times (a bridged buffer read in a loop): from then on
 * every access takes the fast path, the module holding what it held
 * before 2026-12-03. */
int nb_mem_join(struct nb_program* p);
#define NB_HOT_HITS 8192

/* Number of functions / host bindings of a linked program. */
int nb_prog_nfuncs(const nb_program* p);
int nb_prog_nhosts(const nb_program* p);

/* The interpreter's function runner (nb_interp.c). */
int nb_interp_run_func(nb_exec* X, int fn_idx, int32_t* out_ret, int* out_returns);

/* Matching end / else positions of every block opener. */
int nb_build_jump_table(const unsigned char* bc, size_t n,
                        int** end_pos, int** else_pos);

#if NB_HAVE_NATIVE
/* Run function fn_idx natively. Returns 0 / 1 (ok / trapped), or -1
 * when it must be interpreted this time (no room on the stack, ...). */
int  nb_native_run(nb_exec* X, int fn_idx, int32_t* out_ret, int* out_returns);
void nb_native_free(nb_program* p);
#endif

#endif
