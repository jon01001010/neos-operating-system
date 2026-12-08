/* nb_validate.c — semantic checks on parsed NB modules.
 *
 * Strategy: per-function abstract interpretation over a typed stack and
 * a block-state stack. We don't try to be a full type-checker — we mirror
 * the heuristics of the HTML asm() validator, which catches the bugs
 * users actually make without requiring a fully-typed instruction set.
 *
 * "Unknown" type (NB_T_NONE used as sentinel here) means we can't infer
 * but the value is still on the stack — arity checks remain valid,
 * type-specific checks are skipped silently.
 */

#include "nb_validate.h"
#include "nb_interp.h"     /* NB_MAX_NEST */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ─── Local dynamic vector ────────────────────────────────────────────── */

#define VEC_INIT_CAP 8
typedef struct { size_t len, cap, elem; } vec_hdr;
static void* vec_new(size_t elem) {
    vec_hdr* h = calloc(1, sizeof(vec_hdr) + elem * VEC_INIT_CAP);
    if (!h) return NULL;
    h->cap = VEC_INIT_CAP; h->elem = elem;
    return (char*)(h + 1);
}
static vec_hdr* vec_h(void* v) { return ((vec_hdr*)v) - 1; }
static size_t   vec_len(void* v) { return v ? vec_h(v)->len : 0; }
static void*    vec_push(void* v, void* e) {
    if (!v) return NULL;
    vec_hdr* h = vec_h(v);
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
static void vec_free(void* v) { if (v) free(vec_h(v)); }

/* ─── Validation handle ───────────────────────────────────────────────── */

struct nb_validation {
    nb_issue* issues; /* vec */
};

static void emit(nb_validation* v, nb_severity sev, const char* func,
                 int line, const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    nb_issue is;
    is.sev = sev;
    is.func = func ? strdup(func) : NULL;
    is.line = line;
    is.message = strdup(buf);
    if (!is.message) { free((void*)is.func); return; }
    void* nv = vec_push(v->issues, &is);
    if (!nv) { free(is.message); free((void*)is.func); return; }
    v->issues = nv;
}

/* ─── Symbolic stack ──────────────────────────────────────────────────── */

#define STACK_MAX 256

typedef struct {
    nb_type t[STACK_MAX]; /* NB_T_NONE used as "unknown" sentinel */
    int     n;
    int     overflow;
    int     underflow;
} sym_stack;

static void s_init(sym_stack* s) { s->n = 0; s->overflow = s->underflow = 0; }
static void s_push(sym_stack* s, nb_type t) {
    if (s->n >= STACK_MAX) { s->overflow = 1; return; }
    s->t[s->n++] = t;
}
static nb_type s_pop(sym_stack* s) {
    if (s->n == 0) { s->underflow = 1; return NB_T_NONE; }
    return s->t[--s->n];
}
static nb_type s_peek(sym_stack* s, int from_top) {
    int i = s->n - 1 - from_top;
    if (i < 0) return NB_T_NONE;
    return s->t[i];
}

/* ─── Block tracking ──────────────────────────────────────────────────── */

typedef enum { BK_BLOCK, BK_LOOP, BK_IF, BK_ELSE } block_kind;

typedef struct {
    block_kind kind;
    int        stack_in;     /* stack depth on entry (for if/else balance) */
    int        if_then_end;  /* depth at end of `then`; -1 if not yet known */
    int        line;
    int        saved_term;   /* outer after_terminator value, restored on end */
} block_st;

/* ─── Helpers: lookups ────────────────────────────────────────────────── */

static const nb_param* find_param_or_local(const nb_func* f, const char* name,
                                           nb_type* out_t) {
    for (int i = 0; i < f->n_params; i++)
        if (!strcmp(f->params[i].name, name)) {
            if (out_t) *out_t = f->params[i].type;
            return &f->params[i];
        }
    for (int i = 0; i < f->n_locals; i++)
        if (!strcmp(f->locals[i].name, name)) {
            if (out_t) *out_t = f->locals[i].type;
            return &f->locals[i];
        }
    return NULL;
}

static const nb_global* find_global(const nb_module* m, const char* name) {
    int n = nb_module_global_count(m);
    for (int i = 0; i < n; i++) {
        const nb_global* g = nb_module_global(m, i);
        if (g && g->name && !strcmp(g->name, name)) return g;
    }
    return NULL;
}

/* Functions every module may call without an extern (nb_validate_known). */
static const nb_host_binding* g_known;
static int g_n_known;
static const nb_host_binding* known_find(const char* name) {
    for (int i = 0; i < g_n_known; i++)
        if (g_known[i].name && !strcmp(g_known[i].name, name)) return &g_known[i];
    return NULL;
}

static const nb_extern* find_extern(const nb_module* m, const char* name) {
    int n = nb_module_extern_count(m);
    for (int i = 0; i < n; i++) {
        const nb_extern* e = nb_module_extern(m, i);
        if (e && e->name && !strcmp(e->name, name)) return e;
    }
    return NULL;
}

static const nb_const* find_const(const nb_module* m, const char* name) {
    int n = nb_module_const_count(m);
    for (int i = 0; i < n; i++) {
        const nb_const* c = nb_module_const(m, i);
        if (c && c->name && !strcmp(c->name, name)) return c;
    }
    return NULL;
}

/* ─── Opcode classification ───────────────────────────────────────────── */

/* Returns 1 if the mnemonic produces an i32 result and pops nothing. */
static int op_pushes_i32(const char* op) {
    return !strcmp(op, "push");
}
static int op_pushes_f32(const char* op) {
    return !strcmp(op, "pushf");
}

/* i32 binary ops: pop 2 i32, push i32. */
static int op_i32_binop(const char* op) {
    static const char* ops[] = {
        "add","sub","mul","div","mod","div_u","mod_u","rem_u",
        "and","or","xor","shl","shr","shr_u",
        "eq","ne","lt","lt_u","gt","gt_u","le","le_u","ge","ge_u",
        NULL };
    for (int i = 0; ops[i]; i++) if (!strcmp(op, ops[i])) return 1;
    return 0;
}
/* i32 unary: pop 1 i32, push i32. */
static int op_i32_unop(const char* op) {
    return !strcmp(op, "eqz") || !strcmp(op, "mem_grow");
}
/* f32 binary. */
static int op_f32_binop(const char* op) {
    static const char* ops[] = {
        "fadd","fsub","fmul","fdiv","fmin","fmax",
        "feq","fne","flt","fgt","fle","fge",
        NULL };
    for (int i = 0; ops[i]; i++) if (!strcmp(op, ops[i])) return 1;
    return 0;
}
static int op_f32_to_f32_unop(const char* op) {
    return !strcmp(op, "fneg") || !strcmp(op, "fabs") || !strcmp(op, "fsqrt");
}
/* f64 binary */
static int op_f64_binop(const char* op) {
    static const char* ops[] = {
        "dadd","dsub","dmul","ddiv","deq","dne","dlt","dgt","dle","dge",
        NULL };
    for (int i = 0; ops[i]; i++) if (!strcmp(op, ops[i])) return 1;
    return 0;
}
/* Conversions: pop one type, push another */
static int op_conversion(const char* op, nb_type* in, nb_type* out) {
    if (!strcmp(op, "i2f")) { *in=NB_T_I32; *out=NB_T_F32; return 1; }
    if (!strcmp(op, "f2i")) { *in=NB_T_F32; *out=NB_T_I32; return 1; }
    if (!strcmp(op, "i2d")) { *in=NB_T_I32; *out=NB_T_F64; return 1; }
    if (!strcmp(op, "d2f")) { *in=NB_T_F64; *out=NB_T_F32; return 1; }
    if (!strcmp(op, "f2d")) { *in=NB_T_F32; *out=NB_T_F64; return 1; }
    if (!strcmp(op, "fbits")){ *in=NB_T_F32; *out=NB_T_I32; return 1; }
    if (!strcmp(op, "bitsf")){ *in=NB_T_I32; *out=NB_T_F32; return 1; }
    return 0;
}

/* "non-control flow continues past this op" */
static int op_terminates(const char* op) {
    return !strcmp(op, "return") || !strcmp(op, "unreachable");
}

/* ─── Function-level validation ──────────────────────────────────────── */

static void check_function(nb_validation* v, const nb_module* m,
                           const nb_func* f) {
    sym_stack stk;
    s_init(&stk);

    block_st blocks[64];
    int n_blocks = 0;

    int after_terminator = 0; /* one warning per terminator-induced run */
    int in_if_then = 0;       /* "are we currently inside an if-then?" */

    for (int idx = 0; idx < f->n_insns; idx++) {
        const nb_insn* in = &f->insns[idx];
        const char* op = in->mnemonic;
        if (!op) continue;

        /* Unreachable-code check. */
        if (after_terminator && strcmp(op, "end") != 0 && strcmp(op, "else") != 0) {
            emit(v, NB_SEV_WARNING, f->name, in->line,
                 "unreachable code after return — \"%s\" will never execute", op);
            after_terminator = 0; /* warn once per run */
        }

        /* Structured control flow */
        if (!strcmp(op, "block") || !strcmp(op, "loop") || !strcmp(op, "if")) {
            /* For `if`, pop the condition FIRST so stack_in records the
             * post-pop depth — that's the baseline the if-body must
             * preserve. */
            if (!strcmp(op, "if")) {
                nb_type c = s_pop(&stk);
                if (c == NB_T_F32 || c == NB_T_F64)
                    emit(v, NB_SEV_WARNING, f->name, in->line,
                         "if condition is %s — expected i32",
                         nb_type_name(c));
                in_if_then = 1;
            }
            if (n_blocks >= NB_MAX_NEST)
                emit(v, NB_SEV_ERROR, f->name, in->line,
                     "nested deeper than %d levels", NB_MAX_NEST);
            if (n_blocks < (int)(sizeof(blocks)/sizeof(blocks[0]))) {
                blocks[n_blocks].kind = !strcmp(op,"block") ? BK_BLOCK :
                                        !strcmp(op,"loop")  ? BK_LOOP  : BK_IF;
                blocks[n_blocks].stack_in = stk.n;
                blocks[n_blocks].if_then_end = -1;
                blocks[n_blocks].line = in->line;
                blocks[n_blocks].saved_term = after_terminator;
                n_blocks++;
            }
            /* New scope starts; terminator state is fresh inside. */
            after_terminator = 0;
            continue;
        }

        if (!strcmp(op, "else")) {
            if (n_blocks == 0 || blocks[n_blocks-1].kind != BK_IF) {
                emit(v, NB_SEV_ERROR, f->name, in->line,
                     "else without matching if");
            } else {
                /* If then-body ended in terminator, mark as "no-fallthrough"
                 * so we don't compare depths at the closing end. We use -1
                 * as the sentinel; the end check ignores -1. */
                blocks[n_blocks-1].if_then_end = after_terminator
                                                 ? -1 : stk.n;
                /* Reset stack to entry depth for else branch */
                stk.n = blocks[n_blocks-1].stack_in;
                blocks[n_blocks-1].kind = BK_ELSE;
            }
            in_if_then = 0;
            after_terminator = 0;
            continue;
        }

        if (!strcmp(op, "end")) {
            int is_last = (idx == f->n_insns - 1);
            int restored_term = 0; /* default if we don't restore */
            if (n_blocks == 0) {
                /* If it's the very last instruction, treat as conventional
                 * function-closing `end`. Otherwise it's a stray `end`. */
                if (!is_last) {
                    emit(v, NB_SEV_ERROR, f->name, in->line,
                         "extra end — more end than block/loop/if");
                }
            } else if (is_last && n_blocks > 0) {
                /* Trailing end "looks like" a function closer, but inner
                 * blocks are still open — user forgot inner end(s). Report
                 * and consume it as if it closed one block (post-walk
                 * check will report the rest). */
                emit(v, NB_SEV_WARNING, f->name, in->line,
                     "trailing end closes function but %d block(s) "
                     "still open — missing inner end?",
                     n_blocks);
                restored_term = blocks[n_blocks-1].saved_term;
                n_blocks--;
            } else {
                block_st* bs = &blocks[n_blocks-1];
                if (bs->kind == BK_ELSE && bs->if_then_end >= 0 &&
                    bs->if_then_end != stk.n && !after_terminator) {
                    emit(v, NB_SEV_WARNING, f->name, in->line,
                         "if/else branches leave different stack depths "
                         "(then:%d else:%d)",
                         bs->if_then_end, stk.n);
                }
                /* IF without else: then-branch must match entry depth.
                 * Skip if the body ended with a terminator (return/jump) —
                 * control never falls through to here. */
                if (bs->kind == BK_IF && stk.n != bs->stack_in &&
                    !after_terminator) {
                    emit(v, NB_SEV_WARNING, f->name, in->line,
                         "if without else changes stack depth "
                         "(entry:%d exit:%d)", bs->stack_in, stk.n);
                }
                /* If the body ended with a terminator, the join point
                 * downstream is reached only via the not-taken edge of
                 * the if (which preserves stack_in). Reset stack to the
                 * entry depth so we don't confuse later checks. */
                if (bs->kind == BK_IF && after_terminator) {
                    stk.n = bs->stack_in;
                }
                /* if/else whose else ended in a terminator but whose then
                 * fell through: the join is reached from the then only,
                 * so its depth is the then's (Q5, pipeline). */
                if (bs->kind == BK_ELSE && after_terminator &&
                    bs->if_then_end >= 0) {
                    stk.n = bs->if_then_end;
                }
                /* If this is an if/else where BOTH branches terminated
                 * (then's if_then_end == -1 sentinel, and else just
                 * terminated → after_terminator), the outer scope can't
                 * reach the join either — propagate the terminator state. */
                int both_terminated = (bs->kind == BK_ELSE &&
                                        bs->if_then_end == -1 &&
                                        after_terminator);
                restored_term = bs->saved_term;
                if (both_terminated) restored_term = 1;
                n_blocks--;
            }
            in_if_then = 0;
            after_terminator = restored_term;
            continue;
        }

        if (!strcmp(op, "branch") || !strcmp(op, "jump")) {
            int label = (in->okind == NB_OPR_I32) ? in->arg.i32 : 0;
            /* An error, not a warning: the interpreter would read outside
             * its block stack (a negative label above all). */
            if (label < 0 || label > n_blocks - 1)
                emit(v, NB_SEV_ERROR, f->name, in->line,
                     "%s %d but block depth is only %d",
                     op, label, n_blocks);
            if (!strcmp(op, "branch")) {
                /* branch is conditional: pops i32 condition */
                nb_type c = s_pop(&stk);
                if (c == NB_T_F32 || c == NB_T_F64)
                    emit(v, NB_SEV_WARNING, f->name, in->line,
                         "branch condition is %s — expected i32",
                         nb_type_name(c));
            }
            /* `jump` is unconditional → terminator */
            if (!strcmp(op, "jump")) after_terminator = 1;
            continue;
        }

        if (!strcmp(op, "return")) {
            /* Type/arity vs declared return */
            if (f->ret == NB_T_NONE) {
                if (stk.n != 0)
                    emit(v, NB_SEV_WARNING, f->name, in->line,
                         "return in void function but %d value(s) on stack",
                         stk.n);
                if (in_if_then) {
                    /* Look ahead: is there code after this if's end? */
                    int depth = 1, has_code_after = 0;
                    for (int k = idx+1; k < f->n_insns && depth > 0; k++) {
                        const char* mk = f->insns[k].mnemonic;
                        if (!mk) continue;
                        if (!strcmp(mk,"block")||!strcmp(mk,"loop")||!strcmp(mk,"if"))
                            depth++;
                        else if (!strcmp(mk,"end")) {
                            depth--;
                            if (depth == 0 && k+1 < f->n_insns) has_code_after = 1;
                        }
                    }
                    if (has_code_after)
                        emit(v, NB_SEV_INFO, f->name, in->line,
                             "return inside if in void function — "
                             "consider inverted guard pattern");
                }
            } else {
                nb_type top = s_peek(&stk, 0);
                if (top != NB_T_NONE && top != f->ret) {
                    emit(v, NB_SEV_WARNING, f->name, in->line,
                         "returns %s but declared -> %s",
                         nb_type_name(top), nb_type_name(f->ret));
                }
                /* Don't pop — return semantically takes the value but we
                 * keep tracking so the final stack-balance check sees it. */
            }
            after_terminator = 1;
            continue;
        }

        /* Stack manipulation */
        if (!strcmp(op, "drop")) { s_pop(&stk); continue; }
        if (!strcmp(op, "dup"))  { nb_type t = s_peek(&stk,0); s_push(&stk,t); continue; }
        if (!strcmp(op, "nop"))  { continue; }
        if (!strcmp(op, "select")) {
            /* pops cond, b, a — pushes one of {a,b}'s type */
            s_pop(&stk); /* cond */
            nb_type b = s_pop(&stk);
            nb_type a = s_pop(&stk);
            s_push(&stk, a != NB_T_NONE ? a : b);
            continue;
        }

        /* Pushes */
        if (op_pushes_i32(op)) {
            /* `push <name>` may be a constant — check it exists */
            if (in->okind == NB_OPR_NAME) {
                if (!find_const(m, in->arg.nm.name))
                    emit(v, NB_SEV_WARNING, f->name, in->line,
                         "push %s — unknown constant", in->arg.nm.name);
            }
            s_push(&stk, NB_T_I32);
            continue;
        }
        if (op_pushes_f32(op)) { s_push(&stk, NB_T_F32); continue; }

        /* Locals/params */
        if (!strcmp(op, "get")) {
            const char* nm = (in->okind == NB_OPR_NAME) ? in->arg.nm.name : NULL;
            nb_type t = NB_T_I32;
            if (nm && !find_param_or_local(f, nm, &t)) {
                emit(v, NB_SEV_ERROR, f->name, in->line,
                     "get %s — unknown variable", nm);
            }
            s_push(&stk, t);
            continue;
        }
        if (!strcmp(op, "set") || !strcmp(op, "tee")) {
            const char* nm = (in->okind == NB_OPR_NAME) ? in->arg.nm.name : NULL;
            nb_type vart = NB_T_I32;
            int known = nm && find_param_or_local(f, nm, &vart) != NULL;
            if (!known && nm)
                emit(v, NB_SEV_ERROR, f->name, in->line,
                     "%s %s — unknown variable", op, nm);
            nb_type st = s_pop(&stk);
            if (known && st != NB_T_NONE && vart != st) {
                if (vart == NB_T_F32 && st == NB_T_I32)
                    emit(v, NB_SEV_WARNING, f->name, in->line,
                         "storing i32 into f32 variable \"%s\" — need i2f", nm);
                else if (vart == NB_T_I32 && st == NB_T_F32)
                    emit(v, NB_SEV_WARNING, f->name, in->line,
                         "storing f32 into i32 variable \"%s\" — need f2i", nm);
                else if (vart == NB_T_F64 && st != NB_T_F64)
                    emit(v, NB_SEV_WARNING, f->name, in->line,
                         "storing %s into f64 variable \"%s\" — need conversion",
                         nb_type_name(st), nm);
            }
            if (!strcmp(op, "tee")) s_push(&stk, vart);
            continue;
        }

        if (!strcmp(op, "global_get")) {
            const char* nm = (in->okind == NB_OPR_NAME) ? in->arg.nm.name : NULL;
            const nb_global* g = nm ? find_global(m, nm) : NULL;
            if (nm && !g)
                emit(v, NB_SEV_ERROR, f->name, in->line,
                     "global_get %s — unknown global", nm);
            s_push(&stk, g ? g->type : NB_T_I32);
            continue;
        }
        if (!strcmp(op, "global_set")) {
            const char* nm = (in->okind == NB_OPR_NAME) ? in->arg.nm.name : NULL;
            const nb_global* g = nm ? find_global(m, nm) : NULL;
            if (nm && !g)
                emit(v, NB_SEV_ERROR, f->name, in->line,
                     "global_set %s — unknown global", nm);
            nb_type st = s_pop(&stk);
            if (g && st != NB_T_NONE && g->type != st) {
                emit(v, NB_SEV_WARNING, f->name, in->line,
                     "storing %s into %s global \"%s\" — need conversion",
                     nb_type_name(st), nb_type_name(g->type), nm);
            }
            continue;
        }

        /* Memory ops */
        if (!strcmp(op, "load") || !strcmp(op, "load8") || !strcmp(op, "load16")) {
            s_pop(&stk); /* addr */
            s_push(&stk, NB_T_I32);
            continue;
        }
        if (!strcmp(op, "store") || !strcmp(op, "store8") || !strcmp(op, "store16")) {
            s_pop(&stk); /* val */
            s_pop(&stk); /* addr */
            continue;
        }
        if (!strcmp(op, "fload"))  { s_pop(&stk); s_push(&stk, NB_T_F32); continue; }
        if (!strcmp(op, "fstore")) { s_pop(&stk); s_pop(&stk); continue; }

        /* Arithmetic / comparison */
        if (op_i32_binop(op)) {
            nb_type t1 = s_pop(&stk);
            nb_type t2 = s_pop(&stk);
            if (t1 == NB_T_F32 || t2 == NB_T_F32)
                emit(v, NB_SEV_WARNING, f->name, in->line,
                     "%s with f32 on stack — need f2i or use f-variant", op);
            else if (t1 == NB_T_F64 || t2 == NB_T_F64)
                emit(v, NB_SEV_WARNING, f->name, in->line,
                     "%s with f64 on stack — need conversion", op);
            s_push(&stk, NB_T_I32);
            continue;
        }
        if (!strcmp(op, "mem_size")) { s_push(&stk, NB_T_I32); continue; }
        if (op_i32_unop(op)) {
            nb_type t = s_pop(&stk);
            if (t == NB_T_F32 || t == NB_T_F64)
                emit(v, NB_SEV_WARNING, f->name, in->line,
                     "%s with %s on stack — need conversion",
                     op, nb_type_name(t));
            s_push(&stk, NB_T_I32);
            continue;
        }
        if (op_f32_binop(op)) {
            nb_type t1 = s_pop(&stk);
            nb_type t2 = s_pop(&stk);
            if (t1 == NB_T_I32 || t2 == NB_T_I32)
                emit(v, NB_SEV_WARNING, f->name, in->line,
                     "%s with i32 on stack — need i2f conversion", op);
            /* feq/fne/etc return i32; faddetc return f32 */
            int returns_i32 = (op[0]=='f' && (op[1]=='e' || op[1]=='n' ||
                                               op[1]=='l' || op[1]=='g'));
            s_push(&stk, returns_i32 ? NB_T_I32 : NB_T_F32);
            continue;
        }
        if (op_f32_to_f32_unop(op)) {
            nb_type t = s_pop(&stk);
            if (t == NB_T_I32)
                emit(v, NB_SEV_WARNING, f->name, in->line,
                     "%s with i32 on stack — need i2f conversion", op);
            s_push(&stk, NB_T_F32);
            continue;
        }
        if (op_f64_binop(op)) {
            nb_type t1 = s_pop(&stk);
            nb_type t2 = s_pop(&stk);
            if (t1 != NB_T_F64 || t2 != NB_T_F64) {
                if (t1 != NB_T_NONE && t2 != NB_T_NONE)
                    emit(v, NB_SEV_WARNING, f->name, in->line,
                         "%s with non-f64 on stack — need conversion", op);
            }
            int returns_i32 = (op[0]=='d' && (op[1]=='e'||op[1]=='n'||
                                               op[1]=='l'||op[1]=='g'));
            s_push(&stk, returns_i32 ? NB_T_I32 : NB_T_F64);
            continue;
        }
        nb_type cin, cout;
        if (op_conversion(op, &cin, &cout)) {
            nb_type t = s_pop(&stk);
            if (t != NB_T_NONE && t != cin)
                emit(v, NB_SEV_WARNING, f->name, in->line,
                     "%s expects %s on stack, found %s",
                     op, nb_type_name(cin), nb_type_name(t));
            s_push(&stk, cout);
            continue;
        }

        /* Calls */
        if (!strcmp(op, "call")) {
            const char* cn = (in->okind == NB_OPR_NAME) ? in->arg.nm.name : NULL;
            if (!cn) {
                emit(v, NB_SEV_ERROR, f->name, in->line, "call without target");
                continue;
            }

            int n_params = 0;
            nb_type ret = NB_T_NONE;
            const nb_type* ptypes = NULL;

            const nb_func* lf = nb_module_find_func(m, cn);
            const nb_extern* ef = find_extern(m, cn);
            if (lf) {
                n_params = lf->n_params;
                ret = lf->ret;
                /* Build a temporary param-types array for type checks. */
                static nb_type tmp_types[32];
                for (int p = 0; p < n_params && p < 32; p++)
                    tmp_types[p] = lf->params[p].type;
                ptypes = tmp_types;
            } else if (ef) {
                n_params = ef->n_params;
                ret = ef->ret;
                ptypes = ef->params;
            } else if (known_find(cn)) {
                const nb_host_binding* kb = known_find(cn);
                n_params = kb->n_params;
                ret = kb->returns ? NB_T_I32 : NB_T_NONE;
            } else {
                emit(v, NB_SEV_ERROR, f->name, in->line,
                     "call to unknown \"%s\" — missing extern or local function",
                     cn);
                /* Continue best-effort: assume 0 params, no return. */
            }

            if (stk.n < n_params) {
                emit(v, NB_SEV_ERROR, f->name, in->line,
                     "call to %s needs %d arg(s) but only %d on stack",
                     cn, n_params, stk.n);
                /* Drain what's there. */
                while (stk.n > 0) s_pop(&stk);
            } else {
                /* Check argument types against declared param types,
                 * matching from the top of the stack (last arg pushed). */
                for (int p = n_params - 1; p >= 0; p--) {
                    nb_type at = s_pop(&stk);
                    nb_type expect = ptypes ? ptypes[p] : NB_T_I32;
                    if (at == NB_T_NONE || expect == NB_T_NONE) continue;
                    if (at != expect) {
                        if (expect == NB_T_F32 && at == NB_T_I32)
                            emit(v, NB_SEV_WARNING, f->name, in->line,
                                 "call %s param %d expects f32 but got i32 — need i2f",
                                 cn, p);
                        else if (expect == NB_T_I32 && at == NB_T_F32)
                            emit(v, NB_SEV_WARNING, f->name, in->line,
                                 "call %s param %d expects i32 but got f32 — need f2i",
                                 cn, p);
                        else
                            emit(v, NB_SEV_WARNING, f->name, in->line,
                                 "call %s param %d expects %s but got %s",
                                 cn, p, nb_type_name(expect), nb_type_name(at));
                    }
                }
            }

            if (ret != NB_T_NONE) {
                s_push(&stk, ret);
                /* Heuristic: warn if the next op clearly leaves the value
                 * stranded (push/pushf/get/global_get all add to stack
                 * without consuming). A following `call` is fine only if
                 * it takes ≥ 1 arg — then it consumes ours. */
                if (idx + 1 < f->n_insns) {
                    const char* nx = f->insns[idx+1].mnemonic;
                    int stranded = 0;
                    if (nx) {
                        if (!strcmp(nx,"push") || !strcmp(nx,"pushf") ||
                            !strcmp(nx,"get")  || !strcmp(nx,"global_get")) {
                            stranded = 1;
                        } else if (!strcmp(nx, "call") &&
                                   f->insns[idx+1].okind == NB_OPR_NAME) {
                            const char* nx_target = f->insns[idx+1].arg.nm.name;
                            const nb_func* nlf = nb_module_find_func(m, nx_target);
                            const nb_extern* nef = find_extern(m, nx_target);
                            int nx_params = nlf ? nlf->n_params :
                                            nef ? nef->n_params : -1;
                            if (nx_params == 0) stranded = 1;
                        }
                    }
                    if (stranded) {
                        emit(v, NB_SEV_INFO, f->name, in->line,
                             "call to %s returns a value but next is "
                             "\"%s\" — forgot set/drop?", cn, nx);
                    }
                }
            }
            continue;
        }

        /* Unknown opcode — let the emitter complain; here we leave
         * the stack as-is so we don't generate cascading false reports. */
    }

    /* Post-walk checks */
    if (n_blocks != 0) {
        emit(v, NB_SEV_WARNING, f->name, blocks[n_blocks-1].line,
             "unbalanced blocks — %d unclosed block/loop/if", n_blocks);
    }
    if (stk.underflow) {
        emit(v, NB_SEV_ERROR, f->name, 0,
             "stack underflow during validation — instructions popped from empty stack");
    }
    if (stk.overflow) {
        emit(v, NB_SEV_ERROR, f->name, 0,
             "stack overflow during validation — exceeded %d slots", STACK_MAX);
    }

    /* Final stack depth vs return type. Look at the last real instruction:
     * if it's a terminator (return, jump, unreachable), trust it.
     * Otherwise check that the final stack matches the declared return. */
    int last = -1;
    for (int i = f->n_insns - 1; i >= 0; i--) {
        const char* mn = f->insns[i].mnemonic;
        if (mn && strcmp(mn, "end") != 0) { last = i; break; }
    }
    int trusted_terminator = (last >= 0 &&
                              (op_terminates(f->insns[last].mnemonic) ||
                               !strcmp(f->insns[last].mnemonic, "jump")));
    if (!trusted_terminator) {
        if (f->ret == NB_T_NONE && stk.n != 0) {
            emit(v, NB_SEV_WARNING, f->name, 0,
                 "void function ends with %d value(s) on stack (expected 0)",
                 stk.n);
        } else if (f->ret != NB_T_NONE && stk.n != 1) {
            emit(v, NB_SEV_WARNING, f->name, 0,
                 "function -> %s ends with %d value(s) on stack (expected 1)",
                 nb_type_name(f->ret), stk.n);
        } else if (f->ret != NB_T_NONE && stk.n == 1) {
            nb_type t = s_peek(&stk, 0);
            if (t != NB_T_NONE && t != f->ret)
                emit(v, NB_SEV_WARNING, f->name, 0,
                     "function ends with %s on stack but declared -> %s",
                     nb_type_name(t), nb_type_name(f->ret));
        }
    }
}

/* ─── Module-level checks ─────────────────────────────────────────────── */

static void check_module(nb_validation* v, const nb_module* m) {
    int nf = nb_module_func_count(m);
    /* Duplicate function names */
    for (int i = 0; i < nf; i++) {
        const nb_func* a = nb_module_func(m, i);
        for (int j = i + 1; j < nf; j++) {
            const nb_func* b = nb_module_func(m, j);
            if (a->name && b->name && !strcmp(a->name, b->name)) {
                emit(v, NB_SEV_WARNING, NULL, b->line,
                     "duplicate function name: \"%s\" — second definition shadows first",
                     a->name);
                break;
            }
        }
    }
    /* Duplicate parameter/local names within a function */
    for (int i = 0; i < nf; i++) {
        const nb_func* f = nb_module_func(m, i);
        for (int p = 0; p < f->n_params; p++) {
            for (int q = p + 1; q < f->n_params; q++)
                if (!strcmp(f->params[p].name, f->params[q].name))
                    emit(v, NB_SEV_ERROR, f->name, f->line,
                         "duplicate param name: \"%s\"", f->params[p].name);
            for (int q = 0; q < f->n_locals; q++)
                if (!strcmp(f->params[p].name, f->locals[q].name))
                    emit(v, NB_SEV_ERROR, f->name, f->line,
                         "local \"%s\" shadows param", f->locals[q].name);
        }
        for (int p = 0; p < f->n_locals; p++)
            for (int q = p + 1; q < f->n_locals; q++)
                if (!strcmp(f->locals[p].name, f->locals[q].name))
                    emit(v, NB_SEV_ERROR, f->name, f->line,
                         "duplicate local name: \"%s\"", f->locals[p].name);
    }
}

/* ─── Public API ──────────────────────────────────────────────────────── */

nb_validation* nb_validate(const nb_module* m) {
    if (!m) return NULL;
    nb_validation* v = calloc(1, sizeof(nb_validation));
    if (!v) return NULL;
    v->issues = vec_new(sizeof(nb_issue));
    if (!v->issues) { free(v); return NULL; }

    check_module(v, m);

    int nf = nb_module_func_count(m);
    for (int i = 0; i < nf; i++)
        check_function(v, m, nb_module_func(m, i));

    return v;
}

nb_validation* nb_validate_known(const nb_module* m, const nb_host_binding* known, int n_known) {
    g_known = known;
    g_n_known = known ? n_known : 0;
    nb_validation* v = nb_validate(m);
    g_known = NULL;
    g_n_known = 0;
    return v;
}

void nb_validation_free(nb_validation* v) {
    if (!v) return;
    int n = (int)vec_len(v->issues);
    for (int i = 0; i < n; i++) {
        free((void*)v->issues[i].func);
        free(v->issues[i].message);
    }
    vec_free(v->issues);
    free(v);
}

int nb_validation_count(const nb_validation* v) {
    return v ? (int)vec_len(v->issues) : 0;
}
const nb_issue* nb_validation_issue(const nb_validation* v, int i) {
    if (!v || i < 0 || i >= (int)vec_len(v->issues)) return NULL;
    return &v->issues[i];
}
int nb_validation_error_count(const nb_validation* v) {
    int c = 0; int n = nb_validation_count(v);
    for (int i = 0; i < n; i++) if (v->issues[i].sev == NB_SEV_ERROR) c++;
    return c;
}
int nb_validation_warning_count(const nb_validation* v) {
    int c = 0; int n = nb_validation_count(v);
    for (int i = 0; i < n; i++) if (v->issues[i].sev == NB_SEV_WARNING) c++;
    return c;
}

void nb_validation_dump(const nb_validation* v, struct _IO_FILE* fp_) {
    FILE* fp = (FILE*)fp_;
    if (!v || !fp) return;
    int n = nb_validation_count(v);
    for (int i = 0; i < n; i++) {
        const nb_issue* is = &v->issues[i];
        const char* sev = is->sev == NB_SEV_ERROR   ? "error"   :
                          is->sev == NB_SEV_WARNING ? "warning" : "info";
        if (is->func)
            fprintf(fp, "%s: %s:%d: %s\n", sev, is->func, is->line, is->message);
        else
            fprintf(fp, "%s: line %d: %s\n", sev, is->line, is->message);
    }
}
