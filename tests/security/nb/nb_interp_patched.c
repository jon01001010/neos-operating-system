/* nb_interp.c — direct interpreter for NB bytecode.
 *
 * Bytecode opcodes (matching nb_emit_bytecode.c):
 *   1=push  2=pushf 3=get  4=set  5=tee  6=drop  7=dup
 *   10=add 11=sub  12=mul  13=div 14=mod
 *   20=eq  21=ne   22=lt   23=gt  24=le   25=ge   26=eqz
 *   30=and 31=or   32=xor  33=shl 34=shr
 *   40=load 41=store 42=load8 43=store8
 *   50=if  51=else 52=end  53=block 54=loop
 *   55=branch 56=jump 57=call 58=return
 *   60=fadd 61=fsub 62=fmul 63=fdiv 64=fneg
 *   65=i2f  66=f2i  67=fload 68=fstore
 *   70=feq  71=fne  72=flt   73=fgt 74=fle 75=fge
 *
 * Most opcodes are bare bytes; push/pushf/get/set/tee/branch/jump/call
 * carry a 4-byte little-endian arg.
 */

#include "nb_interp.h"
#include "nb_interp_priv.h"
#include "nb_native.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ─── Vec helper ──────────────────────────────────────────────────────── */

typedef struct { size_t len, cap, elem; } vec_hdr;
static void* vec_new(size_t e) {
    vec_hdr* h = calloc(1, sizeof(vec_hdr) + e * 8);
    if (!h) return NULL;
    h->cap = 8; h->elem = e;
    return (char*)(h + 1);
}
static vec_hdr* vh(void* v) { return ((vec_hdr*)v) - 1; }
static size_t vlen(void* v) { return v ? vh(v)->len : 0; }
static void* vpush(void* v, void* e) {
    if (!v) return NULL;
    vec_hdr* h = vh(v);
    if (h->len == h->cap) {
        size_t nc = h->cap * 2;
        vec_hdr* nh = realloc(h, sizeof(vec_hdr) + h->elem * nc);
        if (!nh) return NULL;
        nh->cap = nc; h = nh; v = (char*)(h + 1);
    }
    memcpy((char*)v + h->len * h->elem, e, h->elem);
    h->len++;
    return v;
}
static void vfree(void* v) { if (v) free(vh(v)); }

/* The linked program (struct nb_program, pfunc, phost) and the
 * execution context are in nb_interp_priv.h. */

static void apply_data(struct nb_program* p);

/* Default memory size — one WASM page. NB modules' "// memory: N"
 * directive will be respected when we wire it through; for now a
 * single page is enough for every module in the live host. */
#define NB_DEFAULT_MEMORY_PAGES 1
#define NB_PAGE_SIZE            65536
/* Most a module's memory may reach, declared or grown (1024 pages = 64 MB). */
#define NB_MAX_PAGES            1024

static int ensure_memory(nb_program* p) {
    if (p->memory) return 0;
    int pages = p->requested_pages > 0 ? p->requested_pages : NB_DEFAULT_MEMORY_PAGES;
    /* Guard against absurd asks at load time. The runtime grow path is
     * how modules legitimately get past this; the initial allocation is
     * meant for declared steady-state size. */
    if (pages > NB_MAX_PAGES) pages = NB_MAX_PAGES;
    p->memory_size = (size_t)pages * NB_PAGE_SIZE;
    p->memory = calloc(1, p->memory_size);
    return p->memory ? 0 : -1;
}

/* Grow linear memory by `add_pages` 64KB pages. Reallocates the backing
 * buffer; the new tail is zeroed. NB addresses are offsets, so module-
 * visible pointers remain valid. Returns previous page count on success
 * or -1 on failure (allocator refused, or pages would exceed cap).
 * The kernel is the only caller path — modules reach this via
 * host_mem_grow which routes through g_primary_rt. */
int nb_program_mem_grow(nb_program* p, int add_pages) {
    if (!p) return -1;
    if (add_pages <= 0) return -1;
    if (ensure_memory(p) != 0) return -1;
    size_t cur_pages = p->memory_size / NB_PAGE_SIZE;
    size_t new_pages = cur_pages + (size_t)add_pages;
    /* Per-module cap: NB_MAX_PAGES. */
    if (new_pages > NB_MAX_PAGES) return -1;
    size_t new_size = new_pages * NB_PAGE_SIZE;
    uint8_t* nm = (uint8_t*)realloc(p->memory, new_size);
    if (!nm) return -1;
    /* Zero the new tail so growth doesn't expose stale heap bytes. */
    memset(nm + p->memory_size, 0, new_size - p->memory_size);
    p->memory = nm;
    p->memory_size = new_size;
    return (int)cur_pages;
}

/* Setter so the parser/loader can declare initial size before ensure_memory. */
void nb_program_set_initial_pages(nb_program* p, int pages) {
    if (!p) return;
    if (pages < 0) pages = 0;
    if (pages > NB_MAX_PAGES) pages = NB_MAX_PAGES;
    p->requested_pages = pages;
    /* Memory is allocated at link time with the default size; honour a
     * larger declared size by growing it now. */
    size_t want = (size_t)pages * NB_PAGE_SIZE;
    if (p->memory && want > p->memory_size) {
        uint8_t* nm = realloc(p->memory, want);
        if (!nm) return;
        memset(nm + p->memory_size, 0, want - p->memory_size);
        p->memory = nm;
        p->memory_size = want;
    }
    apply_data(p);
}

static void apply_data(struct nb_program* p) {
    if (!p->memory) return;
    for (int i = 0; i < p->n_data; i++) {
        if ((size_t)p->data_off[i] + (size_t)p->data_len[i] <= p->memory_size)
            memcpy(p->memory + p->data_off[i], p->data_bytes[i],
                   (size_t)p->data_len[i]);
    }
}

/* Set the memory base offset added to all load/store addresses.
 * Default is 0 (absolute addressing). The kernel uses non-zero values
 * to give each desktop slot its own per-instance memory region. */
void nb_program_set_mem_base(nb_program* p, uint32_t base) {
    if (!p) return;
    p->mem_base = base;
}

uint32_t nb_program_get_mem_base(const nb_program* p) {
    return p ? p->mem_base : 0;
}

int nb_prog_nfuncs(const nb_program* p) { return p ? (int)vlen(p->funcs) : 0; }
int nb_prog_nhosts(const nb_program* p) { return p ? (int)vlen(p->hosts) : 0; }

/* Find a local function by name. Returns index or -1. */
static int find_func(const nb_program* p, const char* name) {
    int n = (int)vlen(p->funcs);
    for (int i = 0; i < n; i++)
        if (!strcmp(p->funcs[i].name, name)) return i;
    return -1;
}
static int find_host(const phost* hosts, int n, const char* name) {
    for (int i = 0; i < n; i++)
        if (!strcmp(hosts[i].name, name)) return i;
    return -1;
}

/* Read a 4-byte little-endian int from bytecode. */
static int32_t read_le32(const unsigned char* p) {
    return (int32_t)((uint32_t)p[0] |
                     ((uint32_t)p[1] << 8) |
                     ((uint32_t)p[2] << 16) |
                     ((uint32_t)p[3] << 24));
}
static void write_le32(unsigned char* p, uint32_t v) {
    p[0] = v & 0xFF; p[1] = (v >> 8) & 0xFF;
    p[2] = (v >> 16) & 0xFF; p[3] = (v >> 24) & 0xFF;
}

nb_program* nb_program_link(const nb_bytecode* bc,
                            const nb_host_binding* hb, int nhb) {
    if (!bc) return NULL;
    nb_program* p = calloc(1, sizeof(nb_program));
    if (!p) return NULL;
    p->funcs = vec_new(sizeof(pfunc));
    p->hosts = vec_new(sizeof(phost));
    if (!p->funcs || !p->hosts) { nb_program_free(p); return NULL; }

    /* Allocate the linear memory page. */
    if (ensure_memory(p) != 0) { nb_program_free(p); return NULL; }

    /* Copy host bindings */
    for (int i = 0; i < nhb; i++) {
        phost h;
        h.name = strdup(hb[i].name);
        h.n_params = hb[i].n_params;
        h.returns = hb[i].returns;
        h.fn = hb[i].fn;
        h.user = hb[i].user;
        if (!h.name) { nb_program_free(p); return NULL; }
        void* nv = vpush(p->hosts, &h);
        if (!nv) { free(h.name); nb_program_free(p); return NULL; }
        p->hosts = nv;
    }

    p->n_data = nb_bytecode_data_count(bc);
    if (p->n_data > 0) {
        p->data_off   = calloc((size_t)p->n_data, sizeof(uint32_t));
        p->data_bytes = calloc((size_t)p->n_data, sizeof(unsigned char*));
        p->data_len   = calloc((size_t)p->n_data, sizeof(int));
        if (!p->data_off || !p->data_bytes || !p->data_len) {
            nb_program_free(p); return NULL;
        }
        for (int i = 0; i < p->n_data; i++) {
            const unsigned char* b; uint32_t off; int len;
            nb_bytecode_data(bc, i, &off, &b, &len);
            p->data_off[i] = off; p->data_len[i] = len;
            p->data_bytes[i] = malloc((size_t)len);
            if (!p->data_bytes[i]) { nb_program_free(p); return NULL; }
            memcpy(p->data_bytes[i], b, (size_t)len);
        }
        apply_data(p);
    }

    p->n_globals = nb_bytecode_global_count(bc);
    if (p->n_globals > 0) {
        p->globals = calloc((size_t)p->n_globals, sizeof(int32_t));
        if (!p->globals) { nb_program_free(p); return NULL; }
        for (int i = 0; i < p->n_globals; i++)
            p->globals[i] = nb_bytecode_global_init(bc, i);
    }

    /* Copy each function's bytecode and metadata */
    int nf = nb_bytecode_func_count(bc);
    for (int i = 0; i < nf; i++) {
        const nb_emitted_func* f = nb_bytecode_func(bc, i);
        pfunc pf;
        memset(&pf, 0, sizeof(pf));
        pf.name = strdup(f->name);
        pf.param_count = f->param_count;
        pf.local_count = f->local_count;
        pf.returns = f->returns;
        pf.bytecode = malloc(f->bytecode_len);
        if (!pf.name || (f->bytecode_len > 0 && !pf.bytecode)) {
            free(pf.name); free(pf.bytecode);
            nb_program_free(p); return NULL;
        }
        memcpy(pf.bytecode, f->bytecode, f->bytecode_len);
        pf.bytecode_len = f->bytecode_len;
        int nl = f->param_count + f->local_count;
        if (nl > 0 && (pf.lfloat = calloc((size_t)nl, 1)) != NULL) {
            for (int k = 0; k < f->param_count; k++)
                pf.lfloat[k] = f->param_types && f->param_types[k] == NB_T_F32;
            for (int k = 0; k < f->local_count; k++)
                pf.lfloat[f->param_count + k] =
                    f->local_types && f->local_types[k] == NB_T_F32;
        }
        void* nv = vpush(p->funcs, &pf);
        if (!nv) { free(pf.name); free(pf.bytecode); free(pf.lfloat);
                   nb_program_free(p); return NULL; }
        p->funcs = nv;
    }

    /* Resolve call sites. For each function, walk its callSites. */
    int n_hosts = (int)vlen(p->hosts);
    for (int i = 0; i < nf; i++) {
        const nb_emitted_func* f = nb_bytecode_func(bc, i);
        pfunc* pf = &p->funcs[i];
        for (int j = 0; j < f->n_call_sites; j++) {
            const char* target = f->call_targets[j];
            int off = f->call_offsets[j];
            int local = find_func(p, target);
            if (local >= 0) {
                /* Local function index, low bit cleared */
                write_le32(pf->bytecode + off, (uint32_t)local);
            } else {
                int host = find_host(p->hosts, n_hosts, target);
                if (host < 0) {
                    /* Unresolved — bail out */
                    nb_program_free(p);
                    return NULL;
                }
                write_le32(pf->bytecode + off,
                           NB_HOST_BIT | (uint32_t)host);
            }
        }
    }
#if NB_HAVE_NATIVE && defined(NB_NATIVE_AT_LINK)
    /* Test builds: every program runs as native code. */
    nb_program_compile_native(p, NULL);
#endif
    return p;
}

void nb_program_free(nb_program* p) {
    if (!p) return;
#if NB_HAVE_NATIVE
    nb_native_free(p);
#endif
    int nf = (int)vlen(p->funcs);
    for (int i = 0; i < nf; i++) {
        free(p->funcs[i].name);
        free(p->funcs[i].bytecode);
        free(p->funcs[i].jt_end);
        free(p->funcs[i].jt_else);
        free(p->funcs[i].lfloat);
    }
    vfree(p->funcs);
    int nh = (int)vlen(p->hosts);
    for (int i = 0; i < nh; i++) free(p->hosts[i].name);
    vfree(p->hosts);
    free(p->memory);
    free(p->globals);
    if (p->data_bytes)
        for (int i = 0; i < p->n_data; i++) free(p->data_bytes[i]);
    free(p->data_bytes); free(p->data_off); free(p->data_len);
    free(p);
}

int nb_program_mem_read(nb_program* p, uint32_t addr,
                        uint8_t* buf, size_t max_len, size_t* out_len) {
    if (!p || !p->memory || !buf) return -1;
    if (addr >= p->memory_size) {
        if (out_len) *out_len = 0;
        return -1;
    }
    size_t avail = p->memory_size - addr;
    size_t take = max_len < avail ? max_len : avail;
    memcpy(buf, p->memory + addr, take);
    if (out_len) *out_len = take;
    return 0;
}

int nb_program_mem_write(nb_program* p, uint32_t addr,
                         const uint8_t* buf, size_t len) {
    if (!p || !p->memory || !buf) return -1;
    if ((size_t)addr + len > p->memory_size) return -1;
    memcpy(p->memory + addr, buf, len);
    return 0;
}

size_t nb_program_mem_size(const nb_program* p) {
    return p ? p->memory_size : 0;
}

/* ─── Interpreter ────────────────────────────────────────────────────── */

/* Block frame: tracks where to jump for branch/jump/end. */
typedef struct {
    int   kind;       /* 0=block, 1=loop, 2=if, 3=else */
    int   start_pc;   /* opcode position right after the opener */
    int   end_pc;     /* matched 'end' position (precomputed) */
    int   else_pc;    /* for if: position of 'else' or end_pc if none */
    int   stack_in;   /* value-stack depth on entry (for restore) */
} bframe;

/* Pre-scan a function body to compute matching end / else positions
 * for every block opener. Returns 0 on success, -1 on imbalance. The
 * caller frees the returned arrays. */
typedef struct {
    int* end_pos;   /* parallel to bytecode positions; -1 if not opener */
    int* else_pos;
} jump_table;
static int build_jump_table(const unsigned char* bc, size_t n,
                            jump_table* out);

int nb_build_jump_table(const unsigned char* bc, size_t n,
                        int** end_pos, int** else_pos) {
    jump_table jt;
    if (build_jump_table(bc, n, &jt) != 0) return -1;
    *end_pos = jt.end_pos; *else_pos = jt.else_pos;
    return 0;
}

static int build_jump_table(const unsigned char* bc, size_t n,
                            jump_table* out) {
    out->end_pos = malloc(sizeof(int) * n);
    out->else_pos = malloc(sizeof(int) * n);
    if (!out->end_pos || !out->else_pos) {
        free(out->end_pos); free(out->else_pos);
        out->end_pos = NULL; out->else_pos = NULL;
        return -1;
    }
    for (size_t i = 0; i < n; i++) {
        out->end_pos[i] = -1;
        out->else_pos[i] = -1;
    }

    /* Stack of opener positions */
    int* stack = malloc(sizeof(int) * (n + 1));
    if (!stack) { free(out->end_pos); free(out->else_pos); return -1; }
    int sp = 0;

    size_t i = 0;
    while (i < n) {
        unsigned char op = bc[i];
        size_t isz = 1;
        switch (op) {
            case 1: case 2: case 3: case 4: case 5:
            case 8: case 9: case 46:
            case 55: case 56: case 57:
                isz = 5; break;
            default: isz = 1; break;
        }
        if (op == 50 || op == 53 || op == 54) { /* if, block, loop */
            stack[sp++] = (int)i;
        } else if (op == 51) { /* else */
            if (sp == 0) { free(stack); return -1; }
            int opener = stack[sp - 1];
            if (bc[opener] != 50) { /* else only matches if */
                free(stack); return -1;
            }
            out->else_pos[opener] = (int)i;
        } else if (op == 52) { /* end */
            if (sp == 0) {
                /* Trailing function-end: ignore */
                if (i + 1 == n) { i += isz; continue; }
                free(stack); return -1;
            }
            int opener = stack[--sp];
            out->end_pos[opener] = (int)i;
            if (bc[opener] == 50 && out->else_pos[opener] < 0) {
                /* if with no else: else_pos = end_pos */
                out->else_pos[opener] = (int)i;
            }
        }
        i += isz;
    }
    free(stack);
    if (sp != 0) {
        free(out->end_pos); free(out->else_pos);
        return -1;
    }
    return 0;
}

static void free_jump_table(jump_table* jt) {
    free(jt->end_pos); free(jt->else_pos);
    jt->end_pos = NULL; jt->else_pos = NULL;
}

/* Execute one function. Returns 0 on success (return value left in
 * *out_ret if the function returns), or non-zero on trap. */
int nb_interp_run_func(nb_exec* X, int fn_idx,
                       int32_t* out_ret, int* out_returns) {
    nb_program* prog = X->prog;
#if NB_HAVE_NATIVE
    /* Compiled: run the native code (it counts the depth itself). */
    if (prog->funcs[fn_idx].ncode) {
        int nr = nb_native_run(X, fn_idx, out_ret, out_returns);
        if (nr >= 0) return nr;
    }
#endif
    int32_t* stack = X->stack;
    int* sp = &X->sp;
    int sp_cap = X->sp_cap;
    int insn_max = X->insn_max;
    char* trap_msg = X->trap_msg;
    size_t trap_msg_sz = X->trap_msg_sz;
    if (++X->depth > X->depth_max) {
        snprintf(trap_msg, trap_msg_sz, "call depth exceeded %d", X->depth_max);
        return 1;
    }
    pfunc* f = &prog->funcs[fn_idx];

    /* Locals frame (params + locals) */
    int n_locals = f->param_count + f->local_count;
    int32_t* locals = NULL;
    if (n_locals > 0) {
        locals = calloc(n_locals, sizeof(int32_t));
        if (!locals) { snprintf(trap_msg, trap_msg_sz, "OOM"); return 1; }
        /* Pop params from stack into locals[0..param_count-1] */
        if (*sp < f->param_count) {
            free(locals);
            snprintf(trap_msg, trap_msg_sz, "%s: not enough args on stack",
                     f->name);
            return 1;
        }
        for (int i = f->param_count - 1; i >= 0; i--)
            locals[i] = stack[--(*sp)];
    }

    /* The function's jump table is built on its first call and kept:
     * building it means scanning the whole body, which used to happen on
     * every call. */
    if (!f->jt_end) {
        jump_table built;
        if (build_jump_table(f->bytecode, f->bytecode_len, &built) != 0) {
            free(locals);
            snprintf(trap_msg, trap_msg_sz, "%s: malformed control flow", f->name);
            return 1;
        }
        f->jt_end = built.end_pos;
        f->jt_else = built.else_pos;
    }
    jump_table jt = { f->jt_end, f->jt_else };

    /* Block stack — 32 nested block/loop/if is plenty per function.
     * Was 256, shrunk to 32 so bare-metal recursion has room (each call
     * frame eats ~5KB → ran out of 16KB stack at fact(9) before this). */
    bframe bs[32];
    int bsp = 0;

    int sp_base = *sp;  /* operand stack base for this frame */
    uint32_t memoff = 0; /* offset prefix for the next memory op */
    int trap = 0;
    int rc = 0;
    size_t pc = 0;

    while (pc < f->bytecode_len) {
        if (++X->icount > insn_max && insn_max > 0) {
            snprintf(trap_msg, trap_msg_sz, "instruction limit %d exceeded",
                     insn_max);
            /* not `break`: that went on to done_ok, which for a function
             * with a result could replace this message */
            trap = 1; goto done;
        }

        unsigned char op = f->bytecode[pc];
        int32_t arg = 0;
        size_t isz = 1;
        if (op == 1 || op == 2 || op == 3 || op == 4 || op == 5 ||
            op == 8 || op == 9 || op == 46 ||
            op == 55 || op == 56 || op == 57) {
            if (pc + 5 > f->bytecode_len) {
                snprintf(trap_msg, trap_msg_sz,
                         "%s: truncated arg at pc=%zu", f->name, pc);
                trap = 1; break;
            }
            arg = read_le32(f->bytecode + pc + 1);
            isz = 5;
        }

        #define POP() (stack[--(*sp)])
        #define PUSH(v) do { \
            if (*sp >= sp_cap) { \
                snprintf(trap_msg, trap_msg_sz, \
                         "%s: stack overflow", f->name); \
                trap = 1; goto done; \
            } \
            stack[(*sp)++] = (v); \
        } while (0)
        #define NEED(n) do { \
            if (*sp - sp_base < (n)) { \
                snprintf(trap_msg, trap_msg_sz, \
                         "%s: stack underflow at pc=%zu", f->name, pc); \
                trap = 1; goto done; \
            } \
        } while (0)

        switch (op) {
            case 0: /* nop */ break;
            case 1: /* push imm */ PUSH(arg); break;
            case 2: /* pushf — IEEE-754 bits in arg */ PUSH(arg); break;
            case 3: /* get */
                if (arg < 0 || arg >= n_locals) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: get %d out of range", f->name, arg);
                    trap = 1; goto done;
                }
                PUSH(locals[arg]);
                break;
            case 4: /* set */
                NEED(1);
                if (arg < 0 || arg >= n_locals) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: set %d out of range", f->name, arg);
                    trap = 1; goto done;
                }
                locals[arg] = POP();
                break;
            case 5: /* tee */
                NEED(1);
                if (arg < 0 || arg >= n_locals) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: tee %d out of range", f->name, arg);
                    trap = 1; goto done;
                }
                locals[arg] = stack[*sp - 1];
                break;
            case 6: /* drop */ NEED(1); (*sp)--; break;
            case 7: /* dup */
                NEED(1);
                { int32_t top = stack[*sp - 1]; PUSH(top); }
                break;

            /* i32 arithmetic */
            case 10: NEED(2); { int32_t b=POP(),a=POP(); PUSH(a+b); } break;
            case 11: NEED(2); { int32_t b=POP(),a=POP(); PUSH(a-b); } break;
            case 12: NEED(2); { int32_t b=POP(),a=POP(); PUSH(a*b); } break;
            case 13: NEED(2); { int32_t b=POP(),a=POP();
                if (b == 0) { snprintf(trap_msg, trap_msg_sz,
                              "%s: div by zero", f->name);
                              trap = 1; goto done; }
                if (a == INT32_MIN && b == -1) {
                              snprintf(trap_msg, trap_msg_sz,
                              "%s: integer overflow", f->name);
                              trap = 1; goto done; }
                PUSH(a/b); } break;
            case 14: NEED(2); { int32_t b=POP(),a=POP();
                if (b == 0) { snprintf(trap_msg, trap_msg_sz,
                              "%s: mod by zero", f->name);
                              trap = 1; goto done; }
                PUSH(b == -1 ? 0 : a%b); } break;
            case 15: NEED(2); { uint32_t b=(uint32_t)POP(),a=(uint32_t)POP();
                if (b == 0) { snprintf(trap_msg, trap_msg_sz,
                              "%s: div by zero", f->name);
                              trap = 1; goto done; }
                PUSH((int32_t)(a/b)); } break;
            case 16: NEED(2); { uint32_t b=(uint32_t)POP(),a=(uint32_t)POP();
                if (b == 0) { snprintf(trap_msg, trap_msg_sz,
                              "%s: mod by zero", f->name);
                              trap = 1; goto done; }
                PUSH((int32_t)(a%b)); } break;

            /* comparisons (signed) */
            case 20: NEED(2); { int32_t b=POP(),a=POP(); PUSH(a==b); } break;
            case 21: NEED(2); { int32_t b=POP(),a=POP(); PUSH(a!=b); } break;
            case 22: NEED(2); { int32_t b=POP(),a=POP(); PUSH(a<b);  } break;
            case 23: NEED(2); { int32_t b=POP(),a=POP(); PUSH(a>b);  } break;
            case 24: NEED(2); { int32_t b=POP(),a=POP(); PUSH(a<=b); } break;
            case 25: NEED(2); { int32_t b=POP(),a=POP(); PUSH(a>=b); } break;
            case 26: NEED(1); { int32_t a=POP(); PUSH(a==0); } break;
            /* comparisons (unsigned) */
            case 27: NEED(2); { uint32_t b=(uint32_t)POP(),a=(uint32_t)POP(); PUSH(a<b);  } break;
            case 28: NEED(2); { uint32_t b=(uint32_t)POP(),a=(uint32_t)POP(); PUSH(a>b);  } break;
            case 29: NEED(2); { uint32_t b=(uint32_t)POP(),a=(uint32_t)POP(); PUSH(a<=b); } break;
            case 36: NEED(2); { uint32_t b=(uint32_t)POP(),a=(uint32_t)POP(); PUSH(a>=b); } break;

            case 30: NEED(2); { int32_t b=POP(),a=POP(); PUSH(a&b);  } break;
            case 31: NEED(2); { int32_t b=POP(),a=POP(); PUSH(a|b);  } break;
            case 32: NEED(2); { int32_t b=POP(),a=POP(); PUSH(a^b);  } break;
            case 33: NEED(2); { int32_t b=POP(),a=POP(); PUSH((int32_t)((uint32_t)a<<(b&31))); } break;
            case 34: NEED(2); { int32_t b=POP(),a=POP(); PUSH(a>>(b&31)); } break;
            case 35: NEED(2); { int32_t b=POP(),a=POP(); PUSH((int32_t)((uint32_t)a>>(b&31))); } break;

            case 8: /* global_get */
                if (arg < 0 || arg >= prog->n_globals) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: global_get %d out of range", f->name, arg);
                    trap = 1; goto done;
                }
                PUSH(prog->globals[arg]);
                break;
            case 9: /* global_set */
                NEED(1);
                if (arg < 0 || arg >= prog->n_globals) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: global_set %d out of range", f->name, arg);
                    trap = 1; goto done;
                }
                prog->globals[arg] = POP();
                break;
            case 79: /* mem_size: current size in 64 KB pages */
                PUSH((int32_t)(prog->memory_size / NB_PAGE_SIZE));
                break;
            case 80: { /* mem_grow: add n pages; old size, or -1 if refused */
                NEED(1);
                int32_t add = POP();
                if (add == 0) { PUSH((int32_t)(prog->memory_size / NB_PAGE_SIZE)); break; }
                PUSH(add < 0 ? -1 : nb_program_mem_grow(prog, add));
                break;
            }
            case 46: /* memory offset prefix */
                memoff = (uint32_t)arg;
                break;
            case 59: { /* select: c ? a : b */
                NEED(3);
                int32_t c = POP(), b = POP(), a = POP();
                PUSH(c ? a : b);
                break;
            }
            case 44: { /* load16 (unsigned) */
                NEED(1);
                uint32_t addr = (uint32_t)POP() + memoff + prog->mem_base;
                memoff = 0;
                if ((size_t)addr + 2 > prog->memory_size) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: load16 OOB at 0x%x", f->name, addr);
                    trap = 1; goto done;
                }
                uint16_t v16;
                memcpy(&v16, prog->memory + addr, 2);
                PUSH((int32_t)v16);
                break;
            }
            case 45: { /* store16 */
                NEED(2);
                int32_t val = POP();
                uint32_t addr = (uint32_t)POP() + memoff + prog->mem_base;
                memoff = 0;
                if ((size_t)addr + 2 > prog->memory_size) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: store16 OOB at 0x%x", f->name, addr);
                    trap = 1; goto done;
                }
                uint16_t v16 = (uint16_t)val;
                memcpy(prog->memory + addr, &v16, 2);
                break;
            }

            /* Memory ops — backed by p->memory. Address is on stack
             * for loads (replaced by value); for stores, address is
             * pushed first then value, both consumed. */
            case 40: { /* load i32 */
                NEED(1);
                uint32_t addr = (uint32_t)POP() + memoff + prog->mem_base;
                memoff = 0;
                if ((size_t)addr + 4 > prog->memory_size) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: load OOB at 0x%x", f->name, addr);
                    trap = 1; goto done;
                }
                int32_t v;
                memcpy(&v, prog->memory + addr, 4);
                PUSH(v);
                break;
            }
            case 41: { /* store i32 */
                NEED(2);
                int32_t val = POP();
                uint32_t addr = (uint32_t)POP() + memoff + prog->mem_base;
                memoff = 0;
                if ((size_t)addr + 4 > prog->memory_size) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: store OOB at 0x%x", f->name, addr);
                    trap = 1; goto done;
                }
                memcpy(prog->memory + addr, &val, 4);
                break;
            }
            case 42: { /* load8 — sign-extend? live host treats as unsigned. */
                NEED(1);
                uint32_t addr = (uint32_t)POP() + memoff + prog->mem_base;
                memoff = 0;
                if ((size_t)addr + 1 > prog->memory_size) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: load8 OOB at 0x%x", f->name, addr);
                    trap = 1; goto done;
                }
                PUSH((int32_t)prog->memory[addr]);
                break;
            }
            case 43: { /* store8 */
                NEED(2);
                int32_t val = POP();
                uint32_t addr = (uint32_t)POP() + memoff + prog->mem_base;
                memoff = 0;
                if ((size_t)addr + 1 > prog->memory_size) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: store8 OOB at 0x%x", f->name, addr);
                    trap = 1; goto done;
                }
                prog->memory[addr] = (uint8_t)(val & 0xFF);
                break;
            }
            case 67: { /* fload — load f32 (same wire format as i32) */
                NEED(1);
                uint32_t addr = (uint32_t)POP() + memoff + prog->mem_base;
                memoff = 0;
                if ((size_t)addr + 4 > prog->memory_size) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: fload OOB at 0x%x", f->name, addr);
                    trap = 1; goto done;
                }
                int32_t bits;
                memcpy(&bits, prog->memory + addr, 4);
                PUSH(bits);
                break;
            }
            case 68: { /* fstore */
                NEED(2);
                int32_t bits = POP();
                uint32_t addr = (uint32_t)POP() + memoff + prog->mem_base;
                memoff = 0;
                if ((size_t)addr + 4 > prog->memory_size) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: fstore OOB at 0x%x", f->name, addr);
                    trap = 1; goto done;
                }
                memcpy(prog->memory + addr, &bits, 4);
                break;
            }

            /* if (50) */
            case 50: {
                NEED(1);
                int32_t cond = POP();
                int else_target = jt.else_pos[pc];
                int end_target  = jt.end_pos[pc];
                if (bsp>=32){snprintf(trap_msg,trap_msg_sz,"blk");trap=1;goto done;}
                bs[bsp].kind = 2; /* if */
                bs[bsp].start_pc = (int)pc;
                bs[bsp].end_pc = end_target;
                bs[bsp].else_pc = else_target;
                bs[bsp].stack_in = *sp;
                bsp++;
                if (!cond) {
                    /* Jump past `else` (or to end if no else). In the
                     * no-else case, else_pc == end_pc, so jumping past
                     * else_pc also skips the `end` that would otherwise
                     * pop our frame — pop it here. */
                    if (else_target == end_target) {
                        bsp--;
                    }
                    pc = (size_t)else_target + 1;
                    continue;
                }
                /* otherwise fall through into body */
                break;
            }
            case 51: /* else */
                /* End of `then` branch — jump past the matching end,
                 * popping this frame since we won't execute the `end`. */
                if (bsp == 0) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: stray else", f->name);
                    trap = 1; goto done;
                }
                pc = (size_t)bs[bsp-1].end_pc + 1;
                bsp--;
                continue;
            case 52: /* end */
                if (bsp == 0) {
                    /* Trailing function-end: stop */
                    goto done_ok;
                }
                bsp--;
                break;
            case 53: /* block */
                if (bsp>=32){snprintf(trap_msg,trap_msg_sz,"blk");trap=1;goto done;}
                bs[bsp].kind = 0;
                bs[bsp].start_pc = (int)pc;
                bs[bsp].end_pc = jt.end_pos[pc];
                bs[bsp].else_pc = -1;
                bs[bsp].stack_in = *sp;
                bsp++;
                break;
            case 54: /* loop */
                if (bsp>=32){snprintf(trap_msg,trap_msg_sz,"blk");trap=1;goto done;}
                bs[bsp].kind = 1;
                bs[bsp].start_pc = (int)pc;
                bs[bsp].end_pc = jt.end_pos[pc];
                bs[bsp].else_pc = -1;
                bs[bsp].stack_in = *sp;
                bsp++;
                break;

            /* branch (br_if): N = labels to skip up; pop cond */
            case 55: {
                NEED(1);
                int32_t cond = POP();
                if (!cond) break;
                if (arg < 0 || arg >= bsp) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: branch %d out of range", f->name, arg);
                    trap = 1; goto done;
                }
                int target = bsp - 1 - arg;
                if (bs[target].kind == 1) { /* loop: branch goes to top */
                    pc = (size_t)bs[target].start_pc + 1;
                    /* Pop frames inside */
                    bsp = target + 1;
                } else { /* block/if/else: branch goes past end */
                    pc = (size_t)bs[target].end_pc + 1;
                    bsp = target;
                }
                continue;
            }
            /* jump (br): unconditional */
            case 56: {
                if (arg < 0 || arg >= bsp) {
                    snprintf(trap_msg, trap_msg_sz,
                             "%s: jump %d out of range", f->name, arg);
                    trap = 1; goto done;
                }
                int target = bsp - 1 - arg;
                if (bs[target].kind == 1) {
                    pc = (size_t)bs[target].start_pc + 1;
                    bsp = target + 1;
                } else {
                    pc = (size_t)bs[target].end_pc + 1;
                    bsp = target;
                }
                continue;
            }
            case 57: { /* call */
                uint32_t u = (uint32_t)arg;
                if (u & NB_HOST_BIT) {
                    int hi = (int)(u & ~NB_HOST_BIT);
                    int nh = (int)vlen(prog->hosts);
                    if (hi < 0 || hi >= nh) {
                        snprintf(trap_msg, trap_msg_sz,
                                 "%s: bad host index %d", f->name, hi);
                        trap = 1; goto done;
                    }
                    phost* h = &prog->hosts[hi];
                    if (*sp - sp_base < h->n_params) {
                        snprintf(trap_msg, trap_msg_sz,
                                 "%s: call %s needs %d args",
                                 f->name, h->name, h->n_params);
                        trap = 1; goto done;
                    }
                    if (h->fn) {
                        int r = h->fn(h->user, stack, sp);
                        if (r != 0) {
                            snprintf(trap_msg, trap_msg_sz,
                                     "%s: host %s trapped (%d)",
                                     f->name, h->name, r);
                            trap = 1; goto done;
                        }
                    } else {
                        /* No-op host, drop params, push 0 if returns */
                        *sp -= h->n_params;
                        if (h->returns) PUSH(0);
                    }
                } else {
                    int fi = (int)u;
                    int nf = (int)vlen(prog->funcs);
                    if (fi < 0 || fi >= nf) {
                        snprintf(trap_msg, trap_msg_sz,
                                 "%s: bad func index %d", f->name, fi);
                        trap = 1; goto done;
                    }
                    int32_t inner_ret = 0;
                    int inner_returns = 0;
                    int r = nb_interp_run_func(X, fi, &inner_ret, &inner_returns);
                    if (r != 0) { trap = 1; goto done; }
                    if (inner_returns) PUSH(inner_ret);
                }
                break;
            }
            case 58: /* return */
                goto done_ok;

            /* f32 ops — values stored as i32 bit patterns */
            case 60: case 61: case 62: case 63: { /* fadd/fsub/fmul/fdiv */
                NEED(2);
                int32_t bb = POP(), ab = POP();
                float a, b, r;
                memcpy(&a, &ab, 4); memcpy(&b, &bb, 4);
                switch (op) {
                    case 60: r = a + b; break;
                    case 61: r = a - b; break;
                    case 62: r = a * b; break;
                    default: r = a / b; break;
                }
                int32_t rb;
                memcpy(&rb, &r, 4);
                PUSH(rb);
                break;
            }
            case 64: { /* fneg */
                NEED(1);
                int32_t ab = POP();
                float a; memcpy(&a, &ab, 4);
                a = -a;
                int32_t rb; memcpy(&rb, &a, 4);
                PUSH(rb);
                break;
            }
            case 69: case 76: { /* fabs / fsqrt */
                NEED(1);
                int32_t ab = POP();
                float a; memcpy(&a, &ab, 4);
                a = (op == 69) ? __builtin_fabsf(a) : __builtin_sqrtf(a);
                int32_t rb; memcpy(&rb, &a, 4);
                PUSH(rb);
                break;
            }
            case 77: case 78: { /* fmin / fmax (NaN if either is NaN) */
                NEED(2);
                int32_t bb = POP(), ab = POP();
                float a, b, r;
                memcpy(&a, &ab, 4); memcpy(&b, &bb, 4);
                if (a != a)      r = a;
                else if (b != b) r = b;
                else if (op == 77) r = (a < b) ? a : b;
                else               r = (a > b) ? a : b;
                int32_t rb; memcpy(&rb, &r, 4);
                PUSH(rb);
                break;
            }
            case 65: { /* i2f */
                NEED(1);
                int32_t i = POP();
                float fv = (float)i;
                int32_t rb; memcpy(&rb, &fv, 4);
                PUSH(rb);
                break;
            }
            case 66: { /* f2i */
                NEED(1);
                int32_t fb = POP();
                float fv; memcpy(&fv, &fb, 4);
                /* i32.trunc_sat_f32_s: NaN -> 0, out of range saturates */
                int32_t iv;
                if (fv != fv)                iv = 0;
                else if (fv >= 2147483648.0f) iv = INT32_MAX;
                else if (fv < -2147483648.0f) iv = INT32_MIN;
                else                          iv = (int32_t)fv;
                PUSH(iv);
                break;
            }
            case 70: case 71: case 72: case 73: case 74: case 75: {
                NEED(2);
                int32_t bb = POP(), ab = POP();
                float a, b; memcpy(&a, &ab, 4); memcpy(&b, &bb, 4);
                int r;
                switch (op) {
                    case 70: r = a == b; break;
                    case 71: r = a != b; break;
                    case 72: r = a <  b; break;
                    case 73: r = a >  b; break;
                    case 74: r = a <= b; break;
                    default: r = a >= b; break;
                }
                PUSH(r);
                break;
            }

            default:
                snprintf(trap_msg, trap_msg_sz,
                         "%s: unknown opcode %d at pc=%zu", f->name, op, pc);
                trap = 1; goto done;
        }
        pc += isz;

        #undef POP
        #undef PUSH
        #undef NEED
    }

done_ok:
    /* Function returns top of stack if returns. */
    if (f->returns) {
        if (*sp - sp_base < 1) {
            snprintf(trap_msg, trap_msg_sz,
                     "%s: function declared returns but stack empty",
                     f->name);
            trap = 1;
        } else {
            *out_ret = stack[--(*sp)];
            *out_returns = 1;
        }
    }

done:
    if (trap) rc = 1;
    /* On normal return, drop any leftover values to leave caller's stack
     * in a clean state. */
    if (!trap && *sp > sp_base) *sp = sp_base;
    free(locals);
    X->depth--;
    return rc;
}

/* ─── Public entry ────────────────────────────────────────────────────── */

nb_interp_result
nb_interp_call(nb_program* prog, const char* func_name,
               const int32_t* args, int n_args,
               nb_interp_opts* opts_in) {
    nb_interp_result r = {0};
    nb_interp_opts opts = {0};
    if (opts_in) opts = *opts_in;
    if (opts.stack_capacity <= 0) opts.stack_capacity = 1024;
    if (opts.call_depth_max <= 0) opts.call_depth_max = 256;

    if (!prog || !func_name) {
        r.trapped = 1;
        if (opts_in)
            snprintf(opts_in->trap_msg, sizeof(opts_in->trap_msg),
                     "null prog or func_name");
        return r;
    }
    int fi = find_func(prog, func_name);
    if (fi < 0) {
        r.trapped = 1;
        if (opts_in)
            snprintf(opts_in->trap_msg, sizeof(opts_in->trap_msg),
                     "no such function: %s", func_name);
        return r;
    }

    int32_t* stack = malloc(sizeof(int32_t) * opts.stack_capacity);
    if (!stack) {
        r.trapped = 1;
        if (opts_in)
            snprintf(opts_in->trap_msg, sizeof(opts_in->trap_msg), "OOM");
        return r;
    }
    int sp = 0;
    if (n_args > opts.stack_capacity) {
        free(stack);
        r.trapped = 1;
        return r;
    }
    for (int i = 0; i < n_args; i++) stack[sp++] = args[i];

    int32_t ret = 0;
    int returns = 0;
    char trap_buf[256] = {0};
    nb_exec X;
    memset(&X, 0, sizeof X);
    X.prog = prog;
    X.stack = stack;
    X.stack_end = stack + opts.stack_capacity;
    X.sp = sp;
    X.sp_cap = opts.stack_capacity;
    X.depth_max = opts.call_depth_max;
    X.insn_max = opts.instructions_max;
    X.ilimit = opts.instructions_max > 0 ? opts.instructions_max
                                         : ((int64_t)1 << 62);
    X.trap_msg = trap_buf;
    X.trap_msg_sz = sizeof(trap_buf);
    int rc = nb_interp_run_func(&X, fi, &ret, &returns);
    int insn_count = (int)X.icount;
    free(stack);

    r.trapped = (rc != 0);
    r.returns = returns;
    r.value = ret;
    r.insn_count = insn_count;
    if (opts_in) {
        memcpy(opts_in->trap_msg, trap_buf, sizeof(opts_in->trap_msg));
    }
    return r;
}
