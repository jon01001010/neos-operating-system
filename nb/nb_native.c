/* nb_native.c — compile NB bytecode to AArch64 machine code.
 *
 * Each NB function becomes one native function. The compiler walks the
 * bytecode once, keeping a compile-time picture of the operand stack:
 * since NB control flow is structured, the stack depth at every
 * instruction is known when the program is well formed, so each stack
 * slot has a fixed home:
 *
 *   slot d < 9    in w0..w8 (as integer bits) or, for f32 values,
 *   slot d < 15   in s0..s7 / s16..s22
 *   any slot      in memory at frame[d] (the interpreter's operand stack)
 *
 * A slot may also be "lazy": a constant, a copy of a local, or a
 * comparison still in the flags; it is materialised when something
 * needs it. At every branch, label and call the slots are put in their
 * canonical place (register for d < 9, memory above), so all paths
 * into a label agree.
 *
 * Fixed registers:
 *   x19  the nb_exec of the call (operand stack, depth, count, trap text)
 *   x20  the program's linear memory
 *   w21  the memory base offset (prog->mem_base)
 *   x22  the bytes of memory held from 0 (the low piece: an access
 *        past it takes the slow path, which may grow what is held)
 *   x23  instructions left before the budget trap (counts down; the
 *        budget trap is bit 63 turning on)
 *   x24  this frame's operand stack (int32_t*, the interpreter's sp_base)
 * Locals: x25..x28 (kept across calls), x9..x15, s8..s15 (kept),
 * s24..s29; the rest in the machine stack frame. Scratch: x16 x17 x30,
 * s23 s30 s31.
 *
 * Calls between compiled functions are direct `bl`s: x0 points at the
 * callee's frame (its parameters are there, as on the interpreter's
 * stack), w0 comes back 0 (ok) or 1 (trapped), the result is left in
 * frame[0]. Host calls, calls of interpreted functions, mem_grow and
 * traps go through small C helpers below, so they behave exactly as in
 * the interpreter. After every call the memory registers are reloaded
 * (memory may have grown or moved).
 *
 * The instruction count is kept exactly: every NB instruction executed
 * is counted, in one subtraction per straight run of code, and checked
 * (bit 63) at the end of each run and before every call. So a budget
 * trap happens at most one straight run later than in the interpreter.
 *
 * Anything unusual (unbalanced stack at a label, an out-of-range index,
 * an unknown opcode, too deep a stack, ...) makes that function stay
 * interpreted: the compiler emits a small stub that calls the
 * interpreter for it.
 */
#include "nb_interp_priv.h"
#include "nb_native.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !NB_HAVE_NATIVE

int nb_program_compile_native(nb_program* p, nb_native_info* info) {
    (void)p;
    if (info) {
        memset(info, 0, sizeof *info);
        snprintf(info->reason, sizeof info->reason, "native code not built");
    }
    return -1;
}
void nb_program_drop_native(nb_program* p) { (void)p; }
int  nb_program_native_count(const nb_program* p) { (void)p; return 0; }

#else

#include <stddef.h>

/* ─── Registers ──────────────────────────────────────────────────────── */

enum { R_X = 19, R_MEM = 20, R_MB = 21, R_MS = 22, R_BUD = 23, R_FB = 24 };
#define ZR   31
#define RSP  31
#define T0   16
#define T1   17
#define T2   30
#define FT0  30
#define FT1  31
#define FT2  23

/* NB_NATIVE_STRESS (tests only): few registers and long branches
 * everywhere, so the spill, frame-local and long-branch paths run. */
#ifdef NB_NATIVE_STRESS
#define NG_SLOT 3
#define NF_SLOT 4
#else
#define NG_SLOT 9      /* slots with a w register */
#define NF_SLOT 15     /* slots with an s register */
#endif
#define MAXD    1000   /* deepest operand stack compiled */

static int F_of(int d) { return d < 8 ? d : 16 + (d - 8); }

static const int GPOOL[] = { 25, 26, 27, 28, 9, 10, 11, 12, 13, 14, 15 };
#ifdef NB_NATIVE_STRESS
#define NGPOOL 6
#else
#define NGPOOL 11
#endif
#define NG_KEPT 4      /* the first 4 survive calls */
static const int FPOOL[] = { 8, 9, 10, 11, 12, 13, 14, 15, 24, 25, 26, 27, 28, 29 };
#ifdef NB_NATIVE_STRESS
#define NFPOOL 10
#else
#define NFPOOL 14
#endif
#define NF_KEPT 8

/* ─── Instruction encodings ──────────────────────────────────────────── */

#define U(x) ((uint32_t)(x))
#define ADDw(d,n,m)   (0x0B000000u|U(m)<<16|U(n)<<5|U(d))
#define ADDx(d,n,m)   (0x8B000000u|U(m)<<16|U(n)<<5|U(d))
#define SUBw(d,n,m)   (0x4B000000u|U(m)<<16|U(n)<<5|U(d))
#define SUBx(d,n,m)   (0xCB000000u|U(m)<<16|U(n)<<5|U(d))
#define ADDIw(d,n,i)  (0x11000000u|U(i)<<10|U(n)<<5|U(d))
#define ADDIx(d,n,i)  (0x91000000u|U(i)<<10|U(n)<<5|U(d))
#define SUBIw(d,n,i)  (0x51000000u|U(i)<<10|U(n)<<5|U(d))
#define SUBIx(d,n,i)  (0xD1000000u|U(i)<<10|U(n)<<5|U(d))
#define CMPw(n,m)     (0x6B00001Fu|U(m)<<16|U(n)<<5)
#define CMPx(n,m)     (0xEB00001Fu|U(m)<<16|U(n)<<5)
#define CMPIw(n,i)    (0x7100001Fu|U(i)<<10|U(n)<<5)
#define CMNIw(n,i)    (0x3100001Fu|U(i)<<10|U(n)<<5)
#define CMPIw12(n,i)  (0x7140001Fu|U(i)<<10|U(n)<<5)     /* cmp wn, #i << 12 */
#define MULw(d,n,m)   (0x1B007C00u|U(m)<<16|U(n)<<5|U(d))
#define MSUBw(d,n,m,a) (0x1B008000u|U(m)<<16|U(a)<<10|U(n)<<5|U(d))
#define SDIVw(d,n,m)  (0x1AC00C00u|U(m)<<16|U(n)<<5|U(d))
#define UDIVw(d,n,m)  (0x1AC00800u|U(m)<<16|U(n)<<5|U(d))
#define ANDw(d,n,m)   (0x0A000000u|U(m)<<16|U(n)<<5|U(d))
#define ORRw(d,n,m)   (0x2A000000u|U(m)<<16|U(n)<<5|U(d))
#define EORw(d,n,m)   (0x4A000000u|U(m)<<16|U(n)<<5|U(d))
#define LSLVw(d,n,m)  (0x1AC02000u|U(m)<<16|U(n)<<5|U(d))
#define LSRVw(d,n,m)  (0x1AC02400u|U(m)<<16|U(n)<<5|U(d))
#define ASRVw(d,n,m)  (0x1AC02800u|U(m)<<16|U(n)<<5|U(d))
#define UBFMw(d,n,r,s) (0x53000000u|U(r)<<16|U(s)<<10|U(n)<<5|U(d))
#define SBFMw(d,n,r,s) (0x13000000u|U(r)<<16|U(s)<<10|U(n)<<5|U(d))
#define LSRIx(d,n,s)  (0xD340FC00u|U(s)<<16|U(n)<<5|U(d))
#define MOVw(d,m)     (0x2A0003E0u|U(m)<<16|U(d))
#define MOVx(d,m)     (0xAA0003E0u|U(m)<<16|U(d))
#define MOVZw(d,i,h)  (0x52800000u|U(h)<<21|U(i)<<5|U(d))
#define MOVNw(d,i,h)  (0x12800000u|U(h)<<21|U(i)<<5|U(d))
#define MOVKw(d,i,h)  (0x72800000u|U(h)<<21|U(i)<<5|U(d))
#define CSETw(d,c)    (0x1A9F07E0u|U((c)^1)<<12|U(d))
#define CSELw(d,n,m,c) (0x1A800000u|U(m)<<16|U(c)<<12|U(n)<<5|U(d))
#define FCSELs(d,n,m,c) (0x1E200C00u|U(m)<<16|U(c)<<12|U(n)<<5|U(d))
#define FADDs(d,n,m)  (0x1E202800u|U(m)<<16|U(n)<<5|U(d))
#define FSUBs(d,n,m)  (0x1E203800u|U(m)<<16|U(n)<<5|U(d))
#define FMULs(d,n,m)  (0x1E200800u|U(m)<<16|U(n)<<5|U(d))
#define FDIVs(d,n,m)  (0x1E201800u|U(m)<<16|U(n)<<5|U(d))
#define FNEGs(d,n)    (0x1E214000u|U(n)<<5|U(d))
#define FABSs(d,n)    (0x1E20C000u|U(n)<<5|U(d))
#define FSQRTs(d,n)   (0x1E21C000u|U(n)<<5|U(d))
#define FMOVss(d,n)   (0x1E204000u|U(n)<<5|U(d))
#define FMOVsw(d,n)   (0x1E270000u|U(n)<<5|U(d))
#define FMOVws(d,n)   (0x1E260000u|U(n)<<5|U(d))
#define FCMPs(n,m)    (0x1E202000u|U(m)<<16|U(n)<<5)
#define SCVTFsw(d,n)  (0x1E220000u|U(n)<<5|U(d))
#define FCVTZSws(d,n) (0x1E380000u|U(n)<<5|U(d))
#define MOVId0(d)     (0x2F00E400u|U(d))
#define LDRWr(t,n,m)  (0xB8606800u|U(m)<<16|U(n)<<5|U(t))
#define STRWr(t,n,m)  (0xB8206800u|U(m)<<16|U(n)<<5|U(t))
#define LDRBr(t,n,m)  (0x38606800u|U(m)<<16|U(n)<<5|U(t))
#define STRBr(t,n,m)  (0x38206800u|U(m)<<16|U(n)<<5|U(t))
#define LDRHr(t,n,m)  (0x78606800u|U(m)<<16|U(n)<<5|U(t))
#define STRHr(t,n,m)  (0x78206800u|U(m)<<16|U(n)<<5|U(t))
#define LDRSr(t,n,m)  (0xBC606800u|U(m)<<16|U(n)<<5|U(t))
#define STRSr(t,n,m)  (0xBC206800u|U(m)<<16|U(n)<<5|U(t))
#define LDRWi(t,n,o)  (0xB9400000u|U((o)/4)<<10|U(n)<<5|U(t))
#define STRWi(t,n,o)  (0xB9000000u|U((o)/4)<<10|U(n)<<5|U(t))
#define LDRSi(t,n,o)  (0xBD400000u|U((o)/4)<<10|U(n)<<5|U(t))
#define STRSi(t,n,o)  (0xBD000000u|U((o)/4)<<10|U(n)<<5|U(t))
#define LDRXi(t,n,o)  (0xF9400000u|U((o)/8)<<10|U(n)<<5|U(t))
#define STRXi(t,n,o)  (0xF9000000u|U((o)/8)<<10|U(n)<<5|U(t))
#define LDRDi(t,n,o)  (0xFD400000u|U((o)/8)<<10|U(n)<<5|U(t))
#define STRDi(t,n,o)  (0xFD000000u|U((o)/8)<<10|U(n)<<5|U(t))
#define STPXi(t,t2,n,o) (0xA9000000u|(U((o)/8)&0x7F)<<15|U(t2)<<10|U(n)<<5|U(t))
#define LDPXi(t,t2,n,o) (0xA9400000u|(U((o)/8)&0x7F)<<15|U(t2)<<10|U(n)<<5|U(t))
#define STPXpre(t,t2,n,o)  (0xA9800000u|(U((o)/8)&0x7F)<<15|U(t2)<<10|U(n)<<5|U(t))
#define LDPXpost(t,t2,n,o) (0xA8C00000u|(U((o)/8)&0x7F)<<15|U(t2)<<10|U(n)<<5|U(t))
#define STRXpre(t,n,o)  (0xF8000C00u|(U(o)&0x1FF)<<12|U(n)<<5|U(t))
#define LDRXpost(t,n,o) (0xF8400400u|(U(o)&0x1FF)<<12|U(n)<<5|U(t))
#define LDRlit(t)     (0x58000000u|U(t))
#define B_            0x14000000u
#define BL_           0x94000000u
#define BC(c)         (0x54000000u|U(c))
#define CBZw(t)       (0x34000000u|U(t))
#define CBNZw(t)      (0x35000000u|U(t))
#define TBNZ63(t)     (0xB7000000u|U(31)<<19|U(t))
#define TBZ63(t)      (0xB6000000u|U(31)<<19|U(t))
#define BLR(n)        (0xD63F0000u|U(n)<<5)
#define RET_          0xD65F03C0u

enum { C_EQ = 0, C_NE, C_HS, C_LO, C_MI, C_PL, C_VS, C_VC,
       C_HI, C_LS, C_GE, C_LT, C_GT, C_LE };

/* ─── Helpers called from native code ────────────────────────────────── */

enum {
    T_DIV0 = 1, T_MOD0, T_OVF, T_LIMIT, T_DEPTH, T_NORET,
    T_OOB_LOAD, T_OOB_STORE, T_OOB_LOAD8, T_OOB_STORE8,
    T_OOB_LOAD16, T_OOB_STORE16, T_OOB_FLOAD, T_OOB_FSTORE
};

static void h_trap(nb_exec* X, int kind, int fi, uint32_t arg) {
    const char* fn = X->prog->funcs[fi].name;
    char* m = X->trap_msg;
    size_t n = X->trap_msg_sz;
    static const char* const OOB[] = { "load", "store", "load8", "store8",
                                       "load16", "store16", "fload", "fstore" };
    switch (kind) {
    case T_DIV0:  snprintf(m, n, "%s: div by zero", fn); break;
    case T_MOD0:  snprintf(m, n, "%s: mod by zero", fn); break;
    case T_OVF:   snprintf(m, n, "%s: integer overflow", fn); break;
    case T_LIMIT:
        snprintf(m, n, "instruction limit %d exceeded", X->insn_max);
        X->limit_hit = 1;
        break;
    case T_DEPTH: snprintf(m, n, "call depth exceeded %d", X->depth_max); break;
    case T_NORET:
        snprintf(m, n, "%s: function declared returns but stack empty", fn);
        break;
    default:
        if (kind >= T_OOB_LOAD && kind <= T_OOB_FSTORE && X->prog->mem_short)
            snprintf(m, n, "%s: %s at 0x%x: out of memory", fn, OOB[kind - T_OOB_LOAD], arg);
        else if (kind >= T_OOB_LOAD && kind <= T_OOB_FSTORE)
            snprintf(m, n, "%s: %s OOB at 0x%x", fn, OOB[kind - T_OOB_LOAD], arg);
        else
            snprintf(m, n, "%s: trap %d", fn, kind);
        break;
    }
}

/* A host function: the arguments are on the operand stack below top. */
static int h_host(nb_exec* X, int hi, int32_t* top, int fi) {
    phost* h = &X->prog->hosts[hi];
    X->sp = (int)(top - X->stack);
    if (h->fn) {
        int r = h->fn(h->user, X->stack, &X->sp);
        if (r != 0) {
            snprintf(X->trap_msg, X->trap_msg_sz, "%s: host %s trapped (%d)",
                     X->prog->funcs[fi].name, h->name, r);
            return 1;
        }
    } else {
        X->sp -= h->n_params;
        if (h->returns) X->stack[X->sp++] = 0;
    }
    return 0;
}

/* An interpreted function (or a compiled one without room on the stack):
 * its parameters are on the operand stack below top; the result is
 * left where the first parameter was. */
static int h_interp(nb_exec* X, int fi, int32_t* top) {
    X->sp = (int)(top - X->stack);
    int32_t ret = 0;
    int returns = 0;
    int r = nb_interp_run_func(X, fi, &ret, &returns);
    if (r == 0 && returns) X->stack[X->sp] = ret;
    return r;
}

static int32_t h_grow(nb_exec* X, int32_t add) {
    nb_program* p = X->prog;
    if (add == 0) return (int32_t)(p->mem_max / 65536);
    if (add < 0) return -1;
    return nb_program_mem_grow(p, add);
}

/* The slow path of an access (the module's stub, below): 0 when
 * [addr, addr+n) is now held (in the low piece, or the high one), 1 to
 * trap (past the address space, or no memory). */
static int h_mem(nb_exec* X, uint32_t addr, uint32_t n) {
    nb_program* p = X->prog;
    if (p->hi_hits >= NB_HOT_HITS) {         /* the high piece is hot: one piece */
        p->hi_hits = 0;
        nb_mem_join(p);
    }
    return nb_mem_slow(p, addr, n) ? 0 : 1;
}

/* ─── Code buffer, labels, fixups ────────────────────────────────────── */

typedef struct { int pos; int depth; } label;
typedef struct { int at; int lab; int kind; } fixup;     /* kind: 26/19/14 bits */
typedef struct { int lab; int kind; int areg; int pend; } trapsite;
typedef struct { int at; int fi; } callfix;
typedef struct { int lab, back, trap; } slowsite;     /* a memory access's slow path */

enum { K_G, K_F, K_M, K_C, K_L, K_CMP };
typedef struct { unsigned char k; int32_t v; } slot;

typedef struct { int kind; int lend, lelse, ltop; int has_else; } cframe;

/* Literal pool at the start of the module's code (8-byte entries). */
enum { LIT_GLOBALS, LIT_TRAP, LIT_HOST, LIT_INTERP, LIT_GROW, LIT_MEM, N_LIT };

typedef struct {
    uint32_t* w; int n, cap; int oom;
    nb_program* p;
    /* module */
    callfix* cf; int ncf, capcf;
    int* fstart;            /* word index of each function's entry */
    /* function */
    int fi; pfunc* f;
    label* lab; int nlab, caplab;
    fixup* fx; int nfx, capfx;
    trapsite* ts; int nts, capts;
    slowsite* ss; int nss, capss;
    int stub_at;            /* word index of the module's memory stub */
    callfix* fcf; int nfcf, capfcf;
    slot st[MAXD + 8];
    int d, maxd;
    int reach, pend, memoff;
    int longbr;
    const char* fail;
    cframe cs[64]; int csp;
    /* locals */
    int nl;
    unsigned char* lk;      /* 0 w reg, 1 s reg, 2 frame */
    int* lh;                /* register, or frame offset */
    int ngl, nfl;           /* registers used from the pools */
    int frame, off_fsave, off_spill;
    int at_maxd;            /* the instruction holding maxd*4 */
    int l_ret, l_exit, l_restore, l_budget, l_trap, l_fallback, l_depth;
} cc;

static void E(cc* c, uint32_t ins) {
    if (c->n == c->cap) {
        int nc = c->cap ? c->cap * 2 : 4096;
        uint32_t* nw = realloc(c->w, (size_t)nc * 4);
        if (!nw) { c->oom = 1; c->n = 0; return; }
        c->w = nw; c->cap = nc;
    }
    c->w[c->n++] = ins;
}

#define GROW(arr, n, cap) do { \
    if ((n) == (cap)) { \
        int nc_ = (cap) ? (cap) * 2 : 64; \
        void* np_ = realloc((arr), (size_t)nc_ * sizeof(*(arr))); \
        if (!np_) { c->oom = 1; break; } \
        (arr) = np_; (cap) = nc_; \
    } \
} while (0)

static int newlabel(cc* c) {
    GROW(c->lab, c->nlab, c->caplab);
    if (c->oom) return 0;
    c->lab[c->nlab].pos = -1;
    c->lab[c->nlab].depth = -1;
    return c->nlab++;
}
static void fix(cc* c, int lab, int kind) {
    GROW(c->fx, c->nfx, c->capfx);
    if (c->oom) return;
    c->fx[c->nfx].at = c->n;
    c->fx[c->nfx].lab = lab;
    c->fx[c->nfx].kind = kind;
    c->nfx++;
}
static void bind(cc* c, int lab) { c->lab[lab].pos = c->n; }

/* Branches; in long mode a conditional one becomes "skip; b". */
static void br(cc* c, int lab) { fix(c, lab, 26); E(c, B_); }
static void brc(cc* c, int cond, int lab) {
    if (c->longbr) { E(c, BC(cond ^ 1) | (2u << 5)); br(c, lab); return; }
    fix(c, lab, 19); E(c, BC(cond));
}
static void brz(cc* c, int reg, int nz, int lab) {
    if (c->longbr) { E(c, (nz ? CBZw(reg) : CBNZw(reg)) | (2u << 5)); br(c, lab); return; }
    fix(c, lab, 19); E(c, nz ? CBNZw(reg) : CBZw(reg));
}
static void br_budget(cc* c) {
    if (c->longbr) { E(c, TBZ63(R_BUD) | (2u << 5)); br(c, c->l_budget); return; }
    fix(c, c->l_budget, 14); E(c, TBNZ63(R_BUD));
}
static void ldr_lit(cc* c, int reg, int lit) {
    int off = lit * 2 - c->n;          /* in words */
    E(c, LDRlit(reg) | (U(off) & 0x7FFFF) << 5);
}
static void call_lit(cc* c, int lit) { ldr_lit(c, T0, lit); E(c, BLR(T0)); }

static void movi(cc* c, int r, uint32_t v) {
    if ((v & 0xFFFF0000u) == 0)       E(c, MOVZw(r, v, 0));
    else if ((v & 0xFFFFu) == 0)      E(c, MOVZw(r, v >> 16, 1));
    else if ((~v & 0xFFFF0000u) == 0) E(c, MOVNw(r, ~v & 0xFFFF, 0));
    else if ((~v & 0xFFFFu) == 0)     E(c, MOVNw(r, (~v) >> 16, 1));
    else { E(c, MOVZw(r, v & 0xFFFF, 0)); E(c, MOVKw(r, v >> 16, 1)); }
}
/* d = n + imm (32-bit), any imm. */
static void addimm_w(cc* c, int d, int n, int32_t imm) {
    if (imm >= 0 && imm < 4096)        E(c, ADDIw(d, n, imm));
    else if (imm < 0 && imm > -4096)   E(c, SUBIw(d, n, -imm));
    else { movi(c, T1, (uint32_t)imm); E(c, ADDw(d, n, T1)); }
}
/* x-register add of a non-negative byte offset. */
static void addimm_x(cc* c, int d, int n, int imm) {
    if (imm < 4096) E(c, ADDIx(d, n, imm));
    else { movi(c, T1, (uint32_t)imm); E(c, ADDx(d, n, T1)); }
}

/* ─── Execution context field offsets ────────────────────────────────── */

#define XO(f)  ((int)offsetof(nb_exec, f))
#define PO(f)  ((int)offsetof(nb_program, f))

static void reload_mem(cc* c) {
    E(c, LDRXi(T0, R_X, XO(prog)));
    E(c, LDRXi(R_MEM, T0, PO(memory)));
    E(c, LDRXi(R_MS, T0, PO(lo_used)));
    E(c, LDRWi(R_MB, T0, PO(mem_base)));
}
static void sync_out(cc* c) {
    E(c, LDRXi(T0, R_X, XO(ilimit)));
    E(c, SUBx(T0, T0, R_BUD));
    E(c, STRXi(T0, R_X, XO(icount)));
}
static void sync_in(cc* c) {
    E(c, LDRXi(T0, R_X, XO(ilimit)));
    E(c, LDRXi(T1, R_X, XO(icount)));
    E(c, SUBx(R_BUD, T0, T1));
}

/* Count the instructions of the run so far and check the budget. */
static void flush(cc* c) {
    if (c->pend <= 0) return;
    int n = c->pend;
    while (n > 0) { int k = n > 4095 ? 4095 : n; E(c, SUBIx(R_BUD, R_BUD, k)); n -= k; }
    br_budget(c);
    c->pend = 0;
}

/* ─── Slots and locals ───────────────────────────────────────────────── */

static int slot_off(int d) { return d * 4; }

/* Read local i into GPR (returns the register; may use tmp). */
static int local_g(cc* c, int i, int tmp) {
    switch (c->lk[i]) {
    case 0: return c->lh[i];
    case 1: E(c, FMOVws(tmp, c->lh[i])); return tmp;
    default: E(c, LDRWi(tmp, RSP, c->lh[i])); return tmp;
    }
}
static int local_f(cc* c, int i, int ftmp) {
    switch (c->lk[i]) {
    case 1: return c->lh[i];
    case 0: E(c, FMOVsw(ftmp, c->lh[i])); return ftmp;
    default: E(c, LDRSi(ftmp, RSP, c->lh[i])); return ftmp;
    }
}

/* The value of slot j as integer bits in a w register. */
static int gsrc(cc* c, int j, int tmp) {
    slot* s = &c->st[j];
    switch (s->k) {
    case K_G: return j;
    case K_F: E(c, FMOVws(tmp, F_of(j))); return tmp;
    case K_M: E(c, LDRWi(tmp, R_FB, slot_off(j))); return tmp;
    case K_C: movi(c, tmp, (uint32_t)s->v); return tmp;
    case K_L: return local_g(c, s->v, tmp);
    case K_CMP: E(c, CSETw(tmp, s->v)); return tmp;
    }
    return tmp;
}
/* The value of slot j in an s register. */
static int fsrc(cc* c, int j, int ftmp, int gtmp) {
    slot* s = &c->st[j];
    switch (s->k) {
    case K_F: return F_of(j);
    case K_G: E(c, FMOVsw(ftmp, j)); return ftmp;
    case K_M: E(c, LDRSi(ftmp, R_FB, slot_off(j))); return ftmp;
    case K_C:
        if (s->v == 0) { E(c, MOVId0(ftmp)); return ftmp; }
        movi(c, gtmp, (uint32_t)s->v); E(c, FMOVsw(ftmp, gtmp)); return ftmp;
    case K_L: return local_f(c, s->v, ftmp);
    case K_CMP: E(c, CSETw(gtmp, s->v)); E(c, FMOVsw(ftmp, gtmp)); return ftmp;
    }
    return ftmp;
}

/* Store slot j to its memory place (frame[j]). */
static void to_mem(cc* c, int j) {
    slot* s = &c->st[j];
    if (s->k == K_M) return;
    if (s->k == K_F) E(c, STRSi(F_of(j), R_FB, slot_off(j)));
    else if (s->k == K_L && c->lk[s->v] == 1) E(c, STRSi(c->lh[s->v], R_FB, slot_off(j)));
    else if (s->k == K_C && s->v == 0) E(c, STRWi(ZR, R_FB, slot_off(j)));
    else { int r = gsrc(c, j, T0); E(c, STRWi(r, R_FB, slot_off(j))); }
    s->k = K_M;
}
/* Put slot j where every path agrees it is: w register below NG_SLOT,
 * memory above. */
static void canon1(cc* c, int j) {
    slot* s = &c->st[j];
    if (j < NG_SLOT) {
        if (s->k == K_G) return;
        int r = gsrc(c, j, j);
        if (r != j) E(c, MOVw(j, r));
        s->k = K_G;
    } else to_mem(c, j);
}
static void canon(cc* c) { for (int j = 0; j < c->d; j++) canon1(c, j); }

/* Before local i changes: no slot may still be a lazy copy of it. */
static void unshare_local(cc* c, int i, int except) {
    for (int j = 0; j < c->d; j++) {
        if (j == except || c->st[j].k != K_L || c->st[j].v != i) continue;
        if (c->lk[i] == 1 && j < NF_SLOT) {
            E(c, FMOVss(F_of(j), c->lh[i]));
            c->st[j].k = K_F;
        } else canon1(c, j);
    }
}

/* Write slot j's value to local i. */
static void write_local(cc* c, int i, int j) {
    slot* s = &c->st[j];
    if (s->k == K_L && s->v == i) return;
    switch (c->lk[i]) {
    case 0: {
        int L = c->lh[i];
        if (s->k == K_F) E(c, FMOVws(L, F_of(j)));
        else if (s->k == K_M) E(c, LDRWi(L, R_FB, slot_off(j)));
        else if (s->k == K_C) movi(c, L, (uint32_t)s->v);
        else if (s->k == K_CMP) E(c, CSETw(L, s->v));
        else { int r = gsrc(c, j, T0); if (r != L) E(c, MOVw(L, r)); }
        break;
    }
    case 1: {
        int L = c->lh[i];
        if (s->k == K_F) E(c, FMOVss(L, F_of(j)));
        else if (s->k == K_M) E(c, LDRSi(L, R_FB, slot_off(j)));
        else if (s->k == K_L && c->lk[s->v] == 1) E(c, FMOVss(L, c->lh[s->v]));
        else if (s->k == K_C && s->v == 0) E(c, MOVId0(L));
        else { int r = gsrc(c, j, T0); E(c, FMOVsw(L, r)); }
        break;
    }
    default: {
        int o = c->lh[i];
        if (s->k == K_F) E(c, STRSi(F_of(j), RSP, o));
        else if (s->k == K_L && c->lk[s->v] == 1) E(c, STRSi(c->lh[s->v], RSP, o));
        else { int r = gsrc(c, j, T0); E(c, STRWi(r, RSP, o)); }
        break;
    }
    }
}

/* Result destinations: a w register (slot's own or x16, then stored). */
static int gdst(int j) { return j < NG_SLOT ? j : T0; }
static void gfin(cc* c, int j) {
    if (j < NG_SLOT) c->st[j].k = K_G;
    else { E(c, STRWi(T0, R_FB, slot_off(j))); c->st[j].k = K_M; }
}
static int fdst(int j) { return j < NF_SLOT ? F_of(j) : FT0; }
static void ffin(cc* c, int j) {
    if (j < NF_SLOT) c->st[j].k = K_F;
    else { E(c, STRSi(FT0, R_FB, slot_off(j))); c->st[j].k = K_M; }
}
static int gtmp(int j, int scratch) { return j < NG_SLOT ? j : scratch; }
static int ftmp(int j, int scratch) { return j < NF_SLOT ? F_of(j) : scratch; }

static void push(cc* c, int k, int32_t v) {
    c->st[c->d].k = (unsigned char)k;
    c->st[c->d].v = v;
    c->d++;
    if (c->d > c->maxd) c->maxd = c->d;
}

/* ─── Calls ──────────────────────────────────────────────────────────── */

/* Before a call: the arguments (top nargs slots) and every slot held in
 * a caller-saved register go to memory; caller-saved locals are saved. */
static void spill_for_call(cc* c, int nargs) {
    for (int j = 0; j < c->d; j++) {
        slot* s = &c->st[j];
        /* constants and copies of locals stay lazy (locals in caller-
         * saved registers are saved and restored around the call) */
        if (j >= c->d - nargs || s->k == K_G || s->k == K_F || s->k == K_CMP)
            to_mem(c, j);
    }
}
static void save_locals(cc* c, int restore) {
    int o = c->off_spill;
    for (int k = NG_KEPT; k < c->ngl; k++, o += 8)
        E(c, restore ? LDRXi(GPOOL[k], RSP, o) : STRXi(GPOOL[k], RSP, o));
    for (int k = NF_KEPT; k < c->nfl; k++, o += 8)
        E(c, restore ? LDRDi(FPOOL[k], RSP, o) : STRDi(FPOOL[k], RSP, o));
}

/* ─── Labels and control flow ────────────────────────────────────────── */

/* A path reaches label L with the current (canonical) stack. */
static void incoming(cc* c, int L) {
    if (c->memoff) { c->fail = "memory offset across a branch"; return; }
    if (c->lab[L].depth < 0) c->lab[L].depth = c->d;
    else if (c->lab[L].depth != c->d) c->fail = "stack depth differs at a label";
}
static void bind_label(cc* c, int L) {
    bind(c, L);
    if (c->lab[L].depth < 0) { c->reach = 0; return; }
    c->reach = 1;
    c->d = c->lab[L].depth;
    for (int j = 0; j < c->d; j++) c->st[j].k = j < NG_SLOT ? K_G : K_M;
    c->pend = 0;
    c->memoff = 0;
}

/* The condition in slot j (popped) as a branch: taken when nonzero
 * (nz=1) or zero (nz=0). */
static void branch_on(cc* c, int j, int nz, int L) {
    slot* s = &c->st[j];
    if (s->k == K_CMP) {
        int cond = s->v;
        canon(c);
        flush(c);
        brc(c, nz ? cond : cond ^ 1, L);
        return;
    }
    int r;
    if (s->k == K_C) {
        canon(c); flush(c);
        if ((s->v != 0) == nz) br(c, L);
        return;
    }
    r = gsrc(c, j, gtmp(j, T2));
    if (r == T0 || r == T1) { E(c, MOVw(T2, r)); r = T2; }
    canon(c);
    flush(c);
    brz(c, r, nz, L);
}

static void emit_return(cc* c) {
    if (c->f->returns) {
        if (c->d < 1) {
            flush(c);
            E(c, MOVZw(1, T_NORET, 0));
            br(c, c->l_trap);
            return;
        }
        int j = c->d - 1;
        slot* s = &c->st[j];
        if (s->k == K_F) E(c, STRSi(F_of(j), R_FB, 0));
        else if (s->k == K_L && c->lk[s->v] == 1) E(c, STRSi(c->lh[s->v], R_FB, 0));
        else { int r = gsrc(c, j, T0); E(c, STRWi(r, R_FB, 0)); }
    }
    flush(c);
    br(c, c->l_ret);
}

static int trap_at(cc* c, int kind, int areg) {
    GROW(c->ts, c->nts, c->capts);
    if (c->oom) return 0;
    int L = newlabel(c);
    c->ts[c->nts].lab = L;
    c->ts[c->nts].kind = kind;
    c->ts[c->nts].areg = areg;
    c->ts[c->nts].pend = c->pend;
    c->nts++;
    return L;
}

/* ─── Operations ─────────────────────────────────────────────────────── */

static void op_ibin(cc* c, int op) {
    int a = c->d - 2, b = a + 1;
    slot* sb = &c->st[b];
    int rd = gdst(a);
    /* immediate forms */
    if (sb->k == K_C) {
        int32_t k = sb->v;
        if ((op == 10 || op == 11) && k > -4096 && k < 4096) {
            int ra = gsrc(c, a, gtmp(a, T0));
            if (op == 11) k = -k;
            if (k >= 0) E(c, ADDIw(rd, ra, k)); else E(c, SUBIw(rd, ra, -k));
            c->d--; gfin(c, a); return;
        }
        if (op == 33 || op == 34 || op == 35) {
            int s = k & 31;
            int ra = gsrc(c, a, gtmp(a, T0));
            if (s == 0) { if (rd != ra) E(c, MOVw(rd, ra)); }
            else if (op == 33) E(c, UBFMw(rd, ra, (32 - s) & 31, 31 - s));
            else if (op == 34) E(c, SBFMw(rd, ra, s, 31));
            else E(c, UBFMw(rd, ra, s, 31));
            c->d--; gfin(c, a); return;
        }
    }
    int ra = gsrc(c, a, gtmp(a, T0));
    int rb = gsrc(c, b, gtmp(b, T1));
    switch (op) {
    case 10: E(c, ADDw(rd, ra, rb)); break;
    case 11: E(c, SUBw(rd, ra, rb)); break;
    case 12: E(c, MULw(rd, ra, rb)); break;
    case 30: E(c, ANDw(rd, ra, rb)); break;
    case 31: E(c, ORRw(rd, ra, rb)); break;
    case 32: E(c, EORw(rd, ra, rb)); break;
    case 33: E(c, LSLVw(rd, ra, rb)); break;
    case 34: E(c, ASRVw(rd, ra, rb)); break;
    case 35: E(c, LSRVw(rd, ra, rb)); break;
    case 13: case 14: case 15: case 16: {
        int known = sb->k == K_C;
        int32_t kv = sb->v;
        if (!known || kv == 0) {
            int L = trap_at(c, (op == 13 || op == 15) ? T_DIV0 : T_MOD0, -1);
            brz(c, rb, 0, L);
        }
        if (op == 13 && (!known || kv == -1)) {
            /* INT_MIN / -1 */
            int Lok = newlabel(c);
            int L = trap_at(c, T_OVF, -1);
            E(c, CMNIw(rb, 1));
            brc(c, C_NE, Lok);
            E(c, CMPIw(ra, 1));
            brc(c, C_VS, L);
            bind(c, Lok);
        }
        if (op == 13) E(c, SDIVw(rd, ra, rb));
        else if (op == 15) E(c, UDIVw(rd, ra, rb));
        else if (op == 14) { E(c, SDIVw(T2, ra, rb)); E(c, MSUBw(rd, T2, rb, ra)); }
        else { E(c, UDIVw(T2, ra, rb)); E(c, MSUBw(rd, T2, rb, ra)); }
        break;
    }
    }
    c->d--;
    gfin(c, a);
}

static int icond(int op) {
    switch (op) {
    case 20: return C_EQ; case 21: return C_NE; case 22: return C_LT;
    case 23: return C_GT; case 24: return C_LE; case 25: return C_GE;
    case 27: return C_LO; case 28: return C_HI; case 29: return C_LS;
    case 36: return C_HS;
    }
    return C_EQ;
}

static void op_icmp(cc* c, int op) {
    int a = c->d - 2, b = a + 1;
    slot* sb = &c->st[b];
    int ra = gsrc(c, a, gtmp(a, T0));
    if (sb->k == K_C && sb->v >= 0 && sb->v < 4096) E(c, CMPIw(ra, sb->v));
    else if (sb->k == K_C && sb->v < 0 && sb->v > -4096) E(c, CMNIw(ra, -sb->v));
    else { int rb = gsrc(c, b, gtmp(b, T1)); E(c, CMPw(ra, rb)); }
    c->d--;
    c->st[a].k = K_CMP;
    c->st[a].v = icond(op);
}

static void op_fbin(cc* c, int op) {
    int a = c->d - 2, b = a + 1;
    int fa = fsrc(c, a, ftmp(a, FT0), T0);
    int fb = fsrc(c, b, ftmp(b, FT1), T1);
    if (op >= 70 && op <= 75) {
        static const int fc[] = { C_EQ, C_NE, C_MI, C_GT, C_LS, C_GE };
        E(c, FCMPs(fa, fb));
        c->d--;
        c->st[a].k = K_CMP;
        c->st[a].v = fc[op - 70];
        return;
    }
    int fd = fdst(a);
    switch (op) {
    case 60: E(c, FADDs(fd, fa, fb)); break;
    case 61: E(c, FSUBs(fd, fa, fb)); break;
    case 62: E(c, FMULs(fd, fa, fb)); break;
    case 63: E(c, FDIVs(fd, fa, fb)); break;
    case 77: case 78:
        /* a < b ? a : b (fmax: a > b), but a if a is NaN, b if b is */
        E(c, FCMPs(fa, fb));
        E(c, FCSELs(FT2, fa, fb, op == 77 ? C_MI : C_GT));
        E(c, FCMPs(fa, fa));
        E(c, FCSELs(fd, fa, FT2, C_VS));
        break;
    }
    c->d--;
    ffin(c, a);
}

/* Address of a memory access into w16 (bounds-checked for size bytes). */
static void mem_addr(cc* c, int j, int size, int kind) {
    slot* s = &c->st[j];
    if (s->k == K_C) {
        movi(c, T0, (uint32_t)s->v + (uint32_t)c->memoff);
        E(c, ADDw(T0, T0, R_MB));
    } else {
        int r = gsrc(c, j, gtmp(j, T0));
        E(c, ADDw(T0, r, R_MB));
        if (c->memoff) addimm_w(c, T0, T0, c->memoff);
    }
    c->memoff = 0;
    E(c, ADDIx(T1, T0, size));
    E(c, CMPx(T1, R_MS));
    /* past what is held: the slow path (out of line) grows it or finds
     * the high piece and comes back to the access, or traps */
    int tl = trap_at(c, kind, T0);
    GROW(c->ss, c->nss, c->capss);
    if (c->oom) return;
    int sl = newlabel(c), bk = newlabel(c);
    c->ss[c->nss].lab = sl; c->ss[c->nss].back = bk; c->ss[c->nss].trap = tl;
    c->nss++;
    brc(c, C_HI, sl);
    bind(c, bk);
}

static void op_load(cc* c, int op) {
    int a = c->d - 1;
    switch (op) {
    case 40: mem_addr(c, a, 4, T_OOB_LOAD);   E(c, LDRWr(gdst(a), R_MEM, T0)); gfin(c, a); break;
    case 42: mem_addr(c, a, 1, T_OOB_LOAD8);  E(c, LDRBr(gdst(a), R_MEM, T0)); gfin(c, a); break;
    case 44: mem_addr(c, a, 2, T_OOB_LOAD16); E(c, LDRHr(gdst(a), R_MEM, T0)); gfin(c, a); break;
    case 67: mem_addr(c, a, 4, T_OOB_FLOAD);  E(c, LDRSr(fdst(a), R_MEM, T0)); ffin(c, a); break;
    }
}

static void op_store(cc* c, int op) {
    int a = c->d - 2, v = a + 1;
    slot* sv = &c->st[v];
    int isf = 0, rv;
    if (sv->k == K_F && (op == 41 || op == 68)) { isf = 1; rv = F_of(v); }
    else if (sv->k == K_L && c->lk[sv->v] == 1 && (op == 41 || op == 68)) { isf = 1; rv = c->lh[sv->v]; }
    else if (sv->k == K_C && sv->v == 0) rv = ZR;
    else rv = gsrc(c, v, gtmp(v, T2));
    if (rv == T0 || rv == T1) { E(c, MOVw(T2, rv)); rv = T2; }
    int size = op == 43 ? 1 : op == 45 ? 2 : 4;
    int kind = op == 41 ? T_OOB_STORE : op == 43 ? T_OOB_STORE8 :
               op == 45 ? T_OOB_STORE16 : T_OOB_FSTORE;
    mem_addr(c, a, size, kind);
    if (isf) E(c, STRSr(rv, R_MEM, T0));
    else if (size == 1) E(c, STRBr(rv, R_MEM, T0));
    else if (size == 2) E(c, STRHr(rv, R_MEM, T0));
    else E(c, STRWr(rv, R_MEM, T0));
    c->d -= 2;
}

static void op_call(cc* c, uint32_t u) {
    nb_program* p = c->p;
    if (u & NB_HOST_BIT) {
        int hi = (int)(u & ~NB_HOST_BIT);
        int nh = nb_prog_nhosts(p);
        if (hi < 0 || hi >= nh) { c->fail = "bad host index"; return; }
        phost* h = &p->hosts[hi];
        if (c->d < h->n_params) { c->fail = "host call without its arguments"; return; }
        spill_for_call(c, h->n_params);
        flush(c);
        save_locals(c, 0);
        E(c, MOVx(0, R_X));
        movi(c, 1, (uint32_t)hi);
        addimm_x(c, 2, R_FB, c->d * 4);
        movi(c, 3, (uint32_t)c->fi);
        call_lit(c, LIT_HOST);
        brz(c, 0, 1, c->l_exit);
        save_locals(c, 1);
        reload_mem(c);
        c->d -= h->n_params;
        if (h->returns) push(c, K_M, 0);
    } else {
        int fi = (int)u;
        int nf = nb_prog_nfuncs(p);
        if (fi < 0 || fi >= nf) { c->fail = "bad function index"; return; }
        pfunc* g = &p->funcs[fi];
        if (c->d < g->param_count) { c->fail = "call without its arguments"; return; }
        spill_for_call(c, g->param_count);
        flush(c);
        save_locals(c, 0);
        addimm_x(c, 0, R_FB, (c->d - g->param_count) * 4);
        GROW(c->fcf, c->nfcf, c->capfcf);
        if (c->oom) return;
        c->fcf[c->nfcf].at = c->n;
        c->fcf[c->nfcf].fi = fi;
        c->nfcf++;
        E(c, BL_);
        brz(c, 0, 1, c->l_exit);
        save_locals(c, 1);
        reload_mem(c);
        c->d -= g->param_count;
        if (g->returns) push(c, K_M, 0);
    }
}

/* ─── One function ───────────────────────────────────────────────────── */

static int32_t rd32(const unsigned char* b) {
    return (int32_t)((uint32_t)b[0] | (uint32_t)b[1] << 8 |
                     (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24);
}
static int has_arg(int op) {
    return op == 1 || op == 2 || op == 3 || op == 4 || op == 5 || op == 8 ||
           op == 9 || op == 46 || op == 55 || op == 56 || op == 57;
}

/* Give the most used locals registers (uses inside loops count more). */
static int alloc_locals(cc* c) {
    pfunc* f = c->f;
    int nl = f->param_count + f->local_count;
    c->nl = nl;
    c->lk = calloc((size_t)nl + 1, 1);
    c->lh = calloc((size_t)nl + 1, sizeof(int));
    long* w = calloc((size_t)nl + 1, sizeof(long));
    if (!c->lk || !c->lh || !w) { free(w); c->oom = 1; return -1; }
    int loops = 0, kinds[64], nk = 0;
    const unsigned char* bc = f->bytecode;
    for (size_t pc = 0; pc < f->bytecode_len; ) {
        int op = bc[pc];
        int32_t arg = (has_arg(op) && pc + 5 <= f->bytecode_len) ? rd32(bc + pc + 1) : 0;
        if (op == 50 || op == 53 || op == 54) {
            if (nk < 64) kinds[nk] = op == 54;
            nk++;
            if (op == 54) loops++;
        } else if (op == 52 && nk > 0) {
            nk--;
            if (nk < 64 && kinds[nk]) loops--;
        } else if ((op == 3 || op == 4 || op == 5) && arg >= 0 && arg < nl) {
            w[arg] += 1L << (3 * (loops > 5 ? 5 : loops < 0 ? 0 : loops));
        }
        pc += has_arg(op) ? 5 : 1;
    }
    int ng = 0, nfl = 0, moff = 0;
    for (;;) {
        int best = -1;
        for (int i = 0; i < nl; i++)
            if (w[i] >= 0 && (best < 0 || w[i] > w[best])) best = i;
        if (best < 0) break;
        int isf = f->lfloat ? f->lfloat[best] : 0;
        if (!isf && ng < NGPOOL)        { c->lk[best] = 0; c->lh[best] = GPOOL[ng++]; }
        else if (isf && nfl < NFPOOL)   { c->lk[best] = 1; c->lh[best] = FPOOL[nfl++]; }
        else { c->lk[best] = 2; c->lh[best] = moff; moff += 4; }
        w[best] = -1;
    }
    free(w);
    c->ngl = ng; c->nfl = nfl;
    /* frame: x29 x30 | x24..x28 | d8.. kept | spill area | frame locals */
    int nfk = nfl < NF_KEPT ? nfl : NF_KEPT;
    c->off_fsave = 64;
    c->off_spill = c->off_fsave + nfk * 8;
    int nsp = (ng > NG_KEPT ? ng - NG_KEPT : 0) + (nfl > NF_KEPT ? nfl - NF_KEPT : 0);
    int locbase = c->off_spill + nsp * 8;
    for (int i = 0; i < nl; i++) if (c->lk[i] == 2) c->lh[i] += locbase;
    c->frame = (locbase + moff + 15) & ~15;
    if (c->frame > 4080) return -1;
    return 0;
}

static void prologue(cc* c) {
    pfunc* f = c->f;
    E(c, SUBIx(RSP, RSP, c->frame));
    E(c, STPXi(29, 30, RSP, 0));
    E(c, ADDIx(29, RSP, 0));
    E(c, STPXi(24, 25, RSP, 16));
    E(c, STPXi(26, 27, RSP, 32));
    E(c, STRXi(28, RSP, 48));
    int nfk = c->nfl < NF_KEPT ? c->nfl : NF_KEPT;
    for (int k = 0; k < nfk; k++) E(c, STRDi(FPOOL[k], RSP, c->off_fsave + k * 8));
    E(c, MOVx(R_FB, 0));
    /* room on the operand stack? (maxd patched in later) */
    c->at_maxd = c->n;
    E(c, ADDIx(T0, R_FB, 0));
    E(c, LDRXi(T1, R_X, XO(stack_end)));
    E(c, CMPx(T0, T1));
    brc(c, C_HI, c->l_fallback);
    /* call depth */
    E(c, LDRWi(T0, R_X, XO(depth)));
    E(c, ADDIw(T0, T0, 1));
    E(c, STRWi(T0, R_X, XO(depth)));
    E(c, LDRWi(T1, R_X, XO(depth_max)));
    E(c, CMPw(T0, T1));
    brc(c, C_GT, c->l_depth);
    /* parameters from the operand stack, other locals zero */
    for (int i = 0; i < c->nl; i++) {
        int isp = i < f->param_count;
        int h = c->lh[i];
        switch (c->lk[i]) {
        case 0: if (isp) E(c, LDRWi(h, R_FB, i * 4)); else E(c, MOVw(h, ZR)); break;
        case 1: if (isp) E(c, LDRSi(h, R_FB, i * 4)); else E(c, MOVId0(h)); break;
        default:
            if (isp) { E(c, LDRWi(T0, R_FB, i * 4)); E(c, STRWi(T0, RSP, h)); }
            else E(c, STRWi(ZR, RSP, h));
            break;
        }
    }
}

static void epilogue(cc* c) {
    pfunc* f = c->f;
    /* normal return */
    bind(c, c->l_ret);
    E(c, MOVZw(0, 0, 0));
    bind(c, c->l_exit);
    E(c, LDRWi(T0, R_X, XO(depth)));
    E(c, SUBIw(T0, T0, 1));
    E(c, STRWi(T0, R_X, XO(depth)));
    bind(c, c->l_restore);
    int nfk = c->nfl < NF_KEPT ? c->nfl : NF_KEPT;
    for (int k = 0; k < nfk; k++) E(c, LDRDi(FPOOL[k], RSP, c->off_fsave + k * 8));
    E(c, LDPXi(24, 25, RSP, 16));
    E(c, LDPXi(26, 27, RSP, 32));
    E(c, LDRXi(28, RSP, 48));
    E(c, LDPXi(29, 30, RSP, 0));
    E(c, ADDIx(RSP, RSP, c->frame));
    E(c, RET_);
    /* memory accesses past what is held: the module's stub (x30 kept:
     * it may hold a value being stored) */
    for (int k = 0; k < c->nss; k++) {
        slowsite* t = &c->ss[k];
        bind(c, t->lab);
        E(c, STRXpre(30, RSP, -16));
        E(c, BL_ | (U(c->stub_at - c->n) & 0x3FFFFFF));
        E(c, LDRXpost(30, RSP, 16));
        brz(c, T1, 1, t->trap);
        br(c, t->back);
    }
    /* traps at a site: count what ran, then the common path */
    for (int k = 0; k < c->nts; k++) {
        trapsite* t = &c->ts[k];
        bind(c, t->lab);
        int n = t->pend;
        while (n > 0) { int s = n > 4095 ? 4095 : n; E(c, SUBIx(R_BUD, R_BUD, s)); n -= s; }
        if (t->areg >= 0) E(c, MOVw(3, t->areg));
        E(c, MOVZw(1, t->kind, 0));
        br(c, c->l_trap);
    }
    bind(c, c->l_budget);
    E(c, MOVZw(1, T_LIMIT, 0));
    bind(c, c->l_trap);
    E(c, MOVx(0, R_X));
    movi(c, 2, (uint32_t)c->fi);
    call_lit(c, LIT_TRAP);
    E(c, MOVZw(0, 1, 0));
    br(c, c->l_exit);
    /* call depth exceeded: the interpreter does not count it back down */
    bind(c, c->l_depth);
    E(c, MOVx(0, R_X));
    E(c, MOVZw(1, T_DEPTH, 0));
    movi(c, 2, (uint32_t)c->fi);
    call_lit(c, LIT_TRAP);
    E(c, MOVZw(0, 1, 0));
    br(c, c->l_restore);
    /* no room for this frame on the operand stack: interpret it */
    bind(c, c->l_fallback);
    sync_out(c);
    E(c, MOVx(0, R_X));
    movi(c, 1, (uint32_t)c->fi);
    addimm_x(c, 2, R_FB, f->param_count * 4);
    call_lit(c, LIT_INTERP);
    sync_in(c);
    br(c, c->l_restore);
}

/* The stub for a function left to the interpreter. */
static void thunk(cc* c) {
    pfunc* f = c->f;
    E(c, SUBIx(RSP, RSP, 16));
    E(c, STPXi(29, 30, RSP, 0));
    E(c, ADDIx(29, RSP, 0));
    sync_out(c);
    addimm_x(c, 2, 0, f->param_count * 4);
    E(c, MOVx(0, R_X));
    movi(c, 1, (uint32_t)c->fi);
    call_lit(c, LIT_INTERP);
    sync_in(c);
    E(c, LDPXi(29, 30, RSP, 0));
    E(c, ADDIx(RSP, RSP, 16));
    E(c, RET_);
}

static void body(cc* c) {
    pfunc* f = c->f;
    const unsigned char* bc = f->bytecode;
    size_t len = f->bytecode_len;
    int *jt_end = NULL, *jt_else = NULL;
    if (nb_build_jump_table(bc, len, &jt_end, &jt_else) != 0) {
        c->fail = "malformed control flow";
        return;
    }
    nb_program* p = c->p;
    int nl = c->nl;
    size_t pc = 0;
    c->reach = 1; c->d = 0; c->maxd = 0; c->pend = 0; c->memoff = 0; c->csp = 0;
    while (pc < len && !c->fail && !c->oom) {
        int op = bc[pc];
        int32_t arg = 0;
        size_t isz = 1;
        if (has_arg(op)) {
            if (pc + 5 > len) { c->fail = "truncated"; break; }
            arg = rd32(bc + pc + 1);
            isz = 5;
        }
        size_t here = pc;
        pc += isz;

        if (!c->reach) {
            /* dead code: only the block structure matters */
            switch (op) {
            case 50: case 53: case 54: {
                if (c->csp >= 64) { c->fail = "blocks nested too deep"; break; }
                cframe* fr = &c->cs[c->csp++];
                fr->kind = op == 54 ? 1 : op == 50 ? 2 : 0;
                fr->lend = newlabel(c); fr->lelse = newlabel(c); fr->ltop = -1;
                fr->has_else = op == 50 && jt_else[here] != jt_end[here];
                break;
            }
            case 51:
                if (c->csp == 0) { c->fail = "stray else"; break; }
                bind_label(c, c->cs[c->csp - 1].lelse);
                break;
            case 52:
                if (c->csp == 0) { pc = len; break; }
                bind_label(c, c->cs[--c->csp].lend);
                break;
            }
            continue;
        }

        /* a comparison stays in the flags only for its consumer */
        if (c->d > 0 && c->st[c->d - 1].k == K_CMP &&
            op != 26 && op != 55 && op != 50 && op != 59 && op != 6 &&
            op != 4 && op != 5) {
            int j = c->d - 1;
            if (j < NG_SLOT) { E(c, CSETw(j, c->st[j].v)); c->st[j].k = K_G; }
            else { E(c, CSETw(T0, c->st[j].v)); E(c, STRWi(T0, R_FB, slot_off(j))); c->st[j].k = K_M; }
        }
        c->pend++;
        if (c->d >= MAXD) { c->fail = "operand stack too deep"; break; }

#define NEED(n) do { if (c->d < (n)) { c->fail = "stack underflow"; goto out; } } while (0)
        switch (op) {
        case 0: break;
        case 1: case 2: push(c, K_C, arg); break;
        case 3:
            if (arg < 0 || arg >= nl) { c->fail = "local index"; break; }
            push(c, K_L, arg);
            break;
        case 4: case 5:
            NEED(1);
            if (arg < 0 || arg >= nl) { c->fail = "local index"; break; }
            unshare_local(c, arg, c->d - 1);
            write_local(c, arg, c->d - 1);
            if (op == 4) c->d--;
            else { c->st[c->d - 1].k = K_L; c->st[c->d - 1].v = arg; }
            break;
        case 6: NEED(1); c->d--; break;
        case 7: {
            NEED(1);
            int j = c->d - 1;
            slot s = c->st[j];
            if (s.k == K_C || s.k == K_L) { push(c, s.k, s.v); break; }
            int d = c->d;
            if (s.k == K_F && d < NF_SLOT) { E(c, FMOVss(F_of(d), F_of(j))); push(c, K_F, 0); break; }
            if (s.k == K_F) { E(c, STRSi(F_of(j), R_FB, slot_off(d))); push(c, K_M, 0); break; }
            int r = gsrc(c, j, gtmp(j, T0));
            if (d < NG_SLOT) { E(c, MOVw(d, r)); push(c, K_G, 0); }
            else { E(c, STRWi(r, R_FB, slot_off(d))); push(c, K_M, 0); }
            break;
        }
        case 8: {
            if (arg < 0 || arg >= p->n_globals) { c->fail = "global index"; break; }
            int d = c->d;
            ldr_lit(c, T1, LIT_GLOBALS);
            if (arg * 4 > 16380) { addimm_x(c, T1, T1, arg * 4); arg = 0; }
            E(c, LDRWi(gdst(d), T1, arg * 4));
            push(c, K_G, 0);
            gfin(c, d);
            break;
        }
        case 9: {
            NEED(1);
            if (arg < 0 || arg >= p->n_globals) { c->fail = "global index"; break; }
            int j = c->d - 1;
            slot* s = &c->st[j];
            int isf = 0, r;
            if (s->k == K_F) { isf = 1; r = F_of(j); }
            else r = gsrc(c, j, gtmp(j, T0));
            ldr_lit(c, T1, LIT_GLOBALS);
            if (arg * 4 > 16380) { addimm_x(c, T1, T1, arg * 4); arg = 0; }
            E(c, isf ? STRSi(r, T1, arg * 4) : STRWi(r, T1, arg * 4));
            c->d--;
            break;
        }
        case 10: case 11: case 12: case 13: case 14: case 15: case 16:
        case 30: case 31: case 32: case 33: case 34: case 35:
            NEED(2); op_ibin(c, op); break;
        case 20: case 21: case 22: case 23: case 24: case 25:
        case 27: case 28: case 29: case 36:
            NEED(2); op_icmp(c, op); break;
        case 26: {
            NEED(1);
            int j = c->d - 1;
            if (c->st[j].k == K_CMP) { c->st[j].v ^= 1; break; }
            int r = gsrc(c, j, gtmp(j, T0));
            E(c, CMPIw(r, 0));
            c->st[j].k = K_CMP; c->st[j].v = C_EQ;
            break;
        }
        case 40: case 42: case 44: case 67: NEED(1); op_load(c, op); break;
        case 41: case 43: case 45: case 68: NEED(2); op_store(c, op); break;
        case 46: c->memoff = arg; break;
        case 59: {
            NEED(3);
            int cj = c->d - 1, b = c->d - 2, a = c->d - 3;
            int cond;
            if (c->st[cj].k == K_CMP) cond = c->st[cj].v;
            else {
                int r = gsrc(c, cj, gtmp(cj, T2));
                E(c, CMPIw(r, 0));
                cond = C_NE;
            }
            if (c->st[a].k == K_F && c->st[b].k == K_F) {
                E(c, FCSELs(fdst(a), F_of(a), F_of(b), cond));
                c->d -= 2;
                ffin(c, a);
            } else {
                int ra = gsrc(c, a, gtmp(a, T0));
                int rb = gsrc(c, b, gtmp(b, T1));
                E(c, CSELw(gdst(a), ra, rb, cond));
                c->d -= 2;
                gfin(c, a);
            }
            break;
        }
        case 60: case 61: case 62: case 63: case 77: case 78:
        case 70: case 71: case 72: case 73: case 74: case 75:
            NEED(2); op_fbin(c, op); break;
        case 64: case 69: case 76: {
            NEED(1);
            int j = c->d - 1;
            int fa = fsrc(c, j, ftmp(j, FT0), T0);
            int fd = fdst(j);
            E(c, op == 64 ? FNEGs(fd, fa) : op == 69 ? FABSs(fd, fa) : FSQRTs(fd, fa));
            ffin(c, j);
            break;
        }
        case 65: {
            NEED(1);
            int j = c->d - 1;
            int r = gsrc(c, j, gtmp(j, T0));
            E(c, SCVTFsw(fdst(j), r));
            ffin(c, j);
            break;
        }
        case 66: {
            NEED(1);
            int j = c->d - 1;
            int fa = fsrc(c, j, ftmp(j, FT0), T0);
            E(c, FCVTZSws(gdst(j), fa));
            gfin(c, j);
            break;
        }
        case 79: {
            int d = c->d;
            E(c, LDRXi(T0, R_X, XO(prog)));
            E(c, LDRXi(T0, T0, PO(mem_max)));
            E(c, LSRIx(gdst(d), T0, 16));
            push(c, K_G, 0);
            gfin(c, d);
            break;
        }
        case 80: {
            NEED(1);
            spill_for_call(c, c->d);
            flush(c);
            save_locals(c, 0);
            E(c, LDRWi(1, R_FB, slot_off(c->d - 1)));
            E(c, MOVx(0, R_X));
            call_lit(c, LIT_GROW);
            E(c, STRWi(0, R_FB, slot_off(c->d - 1)));
            save_locals(c, 1);
            reload_mem(c);
            break;
        }

        /* control flow */
        case 53: case 54: {
            if (c->csp >= 64) { c->fail = "blocks nested too deep"; break; }
            cframe* fr = &c->cs[c->csp++];
            fr->kind = op == 54 ? 1 : 0;
            fr->lend = newlabel(c);
            fr->lelse = -1; fr->ltop = -1; fr->has_else = 0;
            if (op == 54) {
                canon(c);
                flush(c);
                fr->ltop = newlabel(c);
                incoming(c, fr->ltop);
                bind_label(c, fr->ltop);
            }
            break;
        }
        case 50: {
            NEED(1);
            if (c->csp >= 64) { c->fail = "blocks nested too deep"; break; }
            cframe* fr = &c->cs[c->csp++];
            fr->kind = 2;
            fr->lend = newlabel(c);
            fr->lelse = newlabel(c);
            fr->ltop = -1;
            fr->has_else = jt_else[here] != jt_end[here];
            int L = fr->has_else ? fr->lelse : fr->lend;
            c->d--;
            branch_on(c, c->d, 0, L);
            incoming(c, L);
            break;
        }
        case 51: {
            if (c->csp == 0 || c->cs[c->csp - 1].kind != 2) { c->fail = "stray else"; break; }
            cframe* fr = &c->cs[c->csp - 1];
            canon(c);
            flush(c);
            incoming(c, fr->lend);
            br(c, fr->lend);
            c->reach = 0;
            bind_label(c, fr->lelse);
            break;
        }
        case 52: {
            if (c->csp == 0) {           /* the function's end */
                emit_return(c);
                c->reach = 0;
                pc = len;
                break;
            }
            cframe* fr = &c->cs[--c->csp];
            canon(c);
            flush(c);
            incoming(c, fr->lend);
            bind_label(c, fr->lend);
            break;
        }
        case 55: case 56: {
            if (op == 55) NEED(1);
            if (arg < 0 || arg >= c->csp) { c->fail = "branch out of range"; break; }
            cframe* fr = &c->cs[c->csp - 1 - arg];
            int L = fr->kind == 1 ? fr->ltop : fr->lend;
            if (op == 55) {
                c->d--;
                branch_on(c, c->d, 1, L);
                incoming(c, L);
            } else {
                canon(c);
                flush(c);
                incoming(c, L);
                br(c, L);
                c->reach = 0;
            }
            break;
        }
        case 57: op_call(c, (uint32_t)arg); break;
        case 58: emit_return(c); c->reach = 0; break;
        default:
            c->fail = "unknown opcode";
            break;
        }
#undef NEED
    }
out:
    if (!c->fail && c->reach) {           /* ran off the end of the bytecode */
        c->pend++;
        c->pend--;
        emit_return(c);
    }
    free(jt_end);
    free(jt_else);
}

/* Patch the function's branches. Returns -1 if one does not reach. */
static int resolve(cc* c) {
    for (int k = 0; k < c->nfx; k++) {
        fixup* x = &c->fx[k];
        int pos = c->lab[x->lab].pos;
        if (pos < 0) return -2;
        int off = pos - x->at;
        uint32_t* w = &c->w[x->at];
        if (x->kind == 26) {
            if (off < -(1 << 25) || off >= (1 << 25)) return -1;
            *w |= U(off) & 0x3FFFFFF;
        } else if (x->kind == 19) {
            if (off < -(1 << 18) || off >= (1 << 18)) return -1;
            *w |= (U(off) & 0x7FFFF) << 5;
        } else {
            if (off < -(1 << 13) || off >= (1 << 13)) return -1;
            *w |= (U(off) & 0x3FFF) << 5;
        }
    }
    return 0;
}

static int compile_func(cc* c, int fi) {
    c->fi = fi;
    c->f = &c->p->funcs[fi];
    int start = c->n;
    for (int attempt = 0; attempt < 2; attempt++) {
        c->n = start;
        c->nlab = 0; c->nfx = 0; c->nts = 0; c->nss = 0; c->nfcf = 0;
        c->fail = NULL;
        c->longbr = attempt;
#ifdef NB_NATIVE_STRESS
        c->longbr = 1;
#endif
        free(c->lk); free(c->lh); c->lk = NULL; c->lh = NULL;
        if (alloc_locals(c) != 0) { c->fail = c->oom ? "out of memory" : "frame too big"; break; }
        c->l_ret = newlabel(c); c->l_exit = newlabel(c); c->l_restore = newlabel(c);
        c->l_budget = newlabel(c); c->l_trap = newlabel(c);
        c->l_fallback = newlabel(c); c->l_depth = newlabel(c);
        prologue(c);
        body(c);
        if (c->oom) return -1;
        if (c->fail) break;
        if (c->maxd * 4 > 4095) { c->fail = "operand stack too deep"; break; }
        c->w[c->at_maxd] |= U(c->maxd * 4) << 10;
        epilogue(c);
        if (c->oom) return -1;
        int r = resolve(c);
        if (r == 0) {
            for (int k = 0; k < c->nfcf; k++) {
                GROW(c->cf, c->ncf, c->capcf);
                if (c->oom) return -1;
                c->cf[c->ncf++] = c->fcf[k];
            }
            c->f->nmaxd = c->maxd;
            return 0;
        }
        if (r == -2) { c->fail = "internal: unbound label"; break; }
    }
    if (!c->fail) c->fail = "branch out of range";
    /* left to the interpreter: a stub calls it */
    c->n = start;
    c->nlab = 0; c->nfx = 0; c->nts = 0; c->nss = 0; c->nfcf = 0;
    thunk(c);
    return c->oom ? -1 : 1;
}

/* The module's memory stub: an access past the low piece's held bytes
 * comes here (x16 the address, x17 its end; x30 the way back, the site
 * kept its own). The high piece (the strings and the bridge) is found
 * here without C: x16 becomes the offset from x20 that reaches it. Else
 * the C slow path grows what is held, every register kept, x20 and x22
 * read again (the answer kept in the flags while the registers come
 * back), and it looks again. Out: w17 0 (go on with x16), 1 (trap;
 * x16 the address). Flags are not kept. */
#define STUB_SAVE 352                  /* x0-x18, x30, d0-d7, d16-d31 */
static void mem_stub(cc* c) {
    c->stub_at = c->n;
    int top = c->n;
    E(c, CMPx(T1, R_MS));
    int b_lo = c->n; E(c, BC(C_LS));               /* -> ok */
    E(c, STPXpre(0, 1, RSP, -16));
    E(c, LDRXi(0, R_X, XO(prog)));
    E(c, LDRXi(1, 0, PO(hi_lo)));
    E(c, CMPx(T0, 1));
    int b_c1 = c->n; E(c, BC(C_LO));               /* -> slow */
    E(c, LDRXi(1, 0, PO(hi_used)));
    E(c, CMPx(T1, 1));
    int b_c2 = c->n; E(c, BC(C_HI));               /* -> slow */
    /* counted: a module that reaches the high piece often (a buffer
     * bridged in, read in a loop) has its pieces joined by the C path,
     * and then every access is the fast one again */
    E(c, LDRWi(1, 0, PO(hi_hits)));
    E(c, ADDIw(1, 1, 1));
    E(c, STRWi(1, 0, PO(hi_hits)));
    E(c, CMPIw12(1, NB_HOT_HITS >> 12));
    int b_c3 = c->n; E(c, BC(C_HS));               /* -> slow */
    E(c, LDRXi(1, 0, PO(hi_off)));
    E(c, ADDx(T0, T0, 1));
    E(c, LDPXpost(0, 1, RSP, 16));
    int ok = c->n;
    E(c, MOVZw(T1, 0, 0));
    E(c, RET_);
    int slow = c->n;
    E(c, LDPXpost(0, 1, RSP, 16));
    E(c, SUBIx(RSP, RSP, STUB_SAVE));
    for (int r = 0; r < 18; r += 2) E(c, STPXi(r, r + 1, RSP, r * 8));
    E(c, STPXi(18, 30, RSP, 144));
    for (int r = 0; r < 8; r++) E(c, STRDi(r, RSP, 160 + r * 8));
    for (int r = 16; r < 32; r++) E(c, STRDi(r, RSP, 224 + (r - 16) * 8));
    E(c, MOVx(0, R_X));
    E(c, MOVw(1, T0));
    E(c, SUBw(2, T1, T0));
    call_lit(c, LIT_MEM);
    E(c, CMPIw(0, 0));                              /* the answer, kept in the flags */
    E(c, LDRXi(0, R_X, XO(prog)));
    E(c, LDRXi(R_MEM, 0, PO(memory)));
    E(c, LDRXi(R_MS, 0, PO(lo_used)));
    for (int r = 16; r < 32; r++) E(c, LDRDi(r, RSP, 224 + (r - 16) * 8));
    for (int r = 0; r < 8; r++) E(c, LDRDi(r, RSP, 160 + r * 8));
    E(c, LDPXi(18, 30, RSP, 144));
    for (int r = 0; r < 18; r += 2) E(c, LDPXi(r, r + 1, RSP, r * 8));
    E(c, ADDIx(RSP, RSP, STUB_SAVE));
    int b_f = c->n; E(c, BC(C_NE));                /* -> fail */
    E(c, B_ | (U(top - c->n) & 0x3FFFFFF));         /* look again */
    int fail = c->n;
    E(c, MOVZw(T1, 1, 0));
    E(c, RET_);
    if (c->oom) return;
    c->w[b_lo] |= (U(ok - b_lo) & 0x7FFFF) << 5;
    c->w[b_c1] |= (U(slow - b_c1) & 0x7FFFF) << 5;
    c->w[b_c2] |= (U(slow - b_c2) & 0x7FFFF) << 5;
    c->w[b_c3] |= (U(slow - b_c3) & 0x7FFFF) << 5;
    c->w[b_f]  |= (U(fail - b_f) & 0x7FFFF) << 5;
}

/* ─── Entry from C ───────────────────────────────────────────────────── */

typedef int (*entry_fn)(nb_exec* X, void* code, int32_t* frame);
static entry_fn g_entry;

static void sync_code(void* start, size_t len) {
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    size_t dline = 4u << ((ctr >> 16) & 15), iline = 4u << (ctr & 15);
    uintptr_t a, e = (uintptr_t)start + len;
    for (a = (uintptr_t)start & ~(dline - 1); a < e; a += dline)
        __asm__ volatile("dc cvau, %0" : : "r"(a) : "memory");
    __asm__ volatile("dsb ish" : : : "memory");
    for (a = (uintptr_t)start & ~(iline - 1); a < e; a += iline)
        __asm__ volatile("ic ivau, %0" : : "r"(a) : "memory");
    /* every core drops what its instruction cache held there */
    __asm__ volatile("dsb ish\n ic ialluis\n dsb ish\n isb" : : : "memory");
}

/* Code memory: from the heap (EL1 may execute normal memory), in 4 KB
 * pages of its own: nothing else the heap hands out (a module's memory,
 * now in 4 KB pieces) shares a page with code. Under QEMU a write to a
 * page that holds translated code throws the translation away: a module
 * writing its data next to code ran 10-25 times slower there. */
static void* code_alloc(size_t bytes, void** raw) {
    size_t whole = (bytes + 4095) & ~(size_t)4095;
    *raw = malloc(whole + 4096);
    if (!*raw) return NULL;
    return (void*)(((uintptr_t)*raw + 4095) & ~(uintptr_t)4095);
}

static int make_entry(void) {
    if (g_entry) return 0;
    cc c;
    memset(&c, 0, sizeof c);
    E(&c, SUBIx(RSP, RSP, 176));
    E(&c, STPXi(29, 30, RSP, 0));
    E(&c, ADDIx(29, RSP, 0));
    for (int r = 19; r <= 28; r += 2) E(&c, STPXi(r, r + 1, RSP, 16 + (r - 19) * 8));
    for (int r = 8; r <= 15; r++) E(&c, STRDi(r, RSP, 96 + (r - 8) * 8));
    E(&c, MOVx(R_X, 0));
    reload_mem(&c);
    sync_in(&c);
    E(&c, MOVx(0, 2));
    E(&c, BLR(1));
    sync_out(&c);
    for (int r = 8; r <= 15; r++) E(&c, LDRDi(r, RSP, 96 + (r - 8) * 8));
    for (int r = 19; r <= 28; r += 2) E(&c, LDPXi(r, r + 1, RSP, 16 + (r - 19) * 8));
    E(&c, LDPXi(29, 30, RSP, 0));
    E(&c, ADDIx(RSP, RSP, 176));
    E(&c, RET_);
    if (c.oom) { free(c.w); return -1; }
    void* raw;
    void* mem = code_alloc((size_t)c.n * 4, &raw);
    if (!mem) { free(c.w); return -1; }
    memcpy(mem, c.w, (size_t)c.n * 4);
    free(c.w);
    sync_code(mem, (size_t)c.n * 4);
    g_entry = (entry_fn)mem;
    return 0;
}

int nb_native_run(nb_exec* X, int fi, int32_t* out_ret, int* out_returns) {
    pfunc* f = &X->prog->funcs[fi];
    int np = f->param_count;
    if (X->sp < np) return -1;
    int base = X->sp - np;
    if (base + f->nmaxd > X->sp_cap) return -1;
    int r = g_entry(X, f->ncode, X->stack + base);
    if (r == 0) {
        if (f->returns) { *out_ret = X->stack[base]; *out_returns = 1; }
        X->sp = base;
        return 0;
    }
    if (X->limit_hit) X->icount = (int64_t)X->insn_max + 1;
    return 1;
}

/* ─── The program ────────────────────────────────────────────────────── */

void nb_native_free(nb_program* p) {
    if (!p) return;
    int nf = nb_prog_nfuncs(p);
    for (int i = 0; i < nf; i++) { p->funcs[i].ncode = NULL; p->funcs[i].nmaxd = 0; }
    free(p->ncode_mem);
    p->ncode_mem = NULL;
    p->ncode_size = 0;
}

void nb_program_drop_native(nb_program* p) { nb_native_free(p); }

int nb_program_native_count(const nb_program* p) {
    if (!p || !p->funcs) return 0;
    int nf = nb_prog_nfuncs(p), n = 0;
    for (int i = 0; i < nf; i++) n += p->funcs[i].ncode != NULL;
    return n;
}

int nb_program_compile_native(nb_program* p, nb_native_info* info) {
    nb_native_info dummy;
    if (!info) info = &dummy;
    memset(info, 0, sizeof *info);
    if (!p || !p->funcs) { snprintf(info->reason, sizeof info->reason, "no program"); return -1; }
    nb_native_free(p);
    if (make_entry() != 0) { snprintf(info->reason, sizeof info->reason, "out of memory"); return -1; }
    int nf = nb_prog_nfuncs(p);
    info->n_funcs = nf;

    cc c;
    memset(&c, 0, sizeof c);
    c.p = p;
    c.fstart = calloc((size_t)nf + 1, sizeof(int));
    char* ok = calloc((size_t)nf + 1, 1);
    if (!c.fstart || !ok) { free(c.fstart); free(ok); snprintf(info->reason, sizeof info->reason, "out of memory"); return -1; }
    for (int k = 0; k < N_LIT * 2; k++) E(&c, 0);
    mem_stub(&c);
    int n_ok = 0;
    for (int fi = 0; fi < nf && !c.oom; fi++) {
        c.fstart[fi] = c.n;
        int r = compile_func(&c, fi);
        if (r == 0) { ok[fi] = 1; n_ok++; }
        else if (r > 0 && !info->reason[0])
            snprintf(info->reason, sizeof info->reason, "%s: %s", p->funcs[fi].name, c.fail);
    }
    free(c.lab); free(c.fx); free(c.ts); free(c.ss); free(c.fcf); free(c.lk); free(c.lh);
    if (c.oom || c.n > (1 << 18) - 16) {
        snprintf(info->reason, sizeof info->reason, c.oom ? "out of memory" : "code too big");
        free(c.w); free(c.cf); free(c.fstart); free(ok);
        return -1;
    }
    for (int k = 0; k < c.ncf; k++) {
        int off = c.fstart[c.cf[k].fi] - c.cf[k].at;
        c.w[c.cf[k].at] |= U(off) & 0x3FFFFFF;
    }
    void* raw;
    size_t bytes = (size_t)c.n * 4;
    uint32_t* mem = code_alloc(bytes, &raw);
    if (!mem) {
        snprintf(info->reason, sizeof info->reason, "out of memory");
        free(c.w); free(c.cf); free(c.fstart); free(ok);
        return -1;
    }
    memcpy(mem, c.w, bytes);
    uint64_t lit[N_LIT];
    lit[LIT_GLOBALS] = (uint64_t)(uintptr_t)p->globals;
    lit[LIT_TRAP]    = (uint64_t)(uintptr_t)h_trap;
    lit[LIT_HOST]    = (uint64_t)(uintptr_t)h_host;
    lit[LIT_INTERP]  = (uint64_t)(uintptr_t)h_interp;
    lit[LIT_GROW]    = (uint64_t)(uintptr_t)h_grow;
    lit[LIT_MEM]     = (uint64_t)(uintptr_t)h_mem;
    memcpy(mem, lit, sizeof lit);
    sync_code(mem, bytes);
    for (int fi = 0; fi < nf; fi++)
        if (ok[fi]) p->funcs[fi].ncode = mem + c.fstart[fi];
    p->ncode_mem = raw;
    p->ncode_size = bytes;
    info->n_native = n_ok;
    info->code_bytes = bytes;
    free(c.w); free(c.cf); free(c.fstart); free(ok);
    return n_ok;
}

#endif /* NB_HAVE_NATIVE */
