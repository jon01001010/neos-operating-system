/* nb_emit_bytecode.c — AST → JSON bytecode (nbasm.js-compatible). */

#include "nb_emit_bytecode.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ─── Opcode table (matches nbasm.js exactly) ────────────────────────── */

typedef struct { const char* name; unsigned char code; } op_def;
static const op_def OPS[] = {
    {"nop",0},  {"push",1}, {"pushf",2}, {"get",3}, {"set",4}, {"tee",5},
    {"drop",6}, {"dup",7},
    /* WASM globals (global.get / global.set). The 4-byte arg is the index
     * into the module's `global` declarations. */
    {"global_get",8}, {"global_set",9},
    {"add",10}, {"sub",11}, {"mul",12}, {"div",13}, {"mod",14},
    /* Unsigned variants are distinct WASM opcodes with different results
     * for values >= 2^31, so each gets its own bytecode. */
    {"div_u",15}, {"mod_u",16}, {"rem_u",16},
    {"eq",20},  {"ne",21},  {"lt",22},  {"gt",23},  {"le",24}, {"ge",25}, {"eqz",26},
    {"lt_u",27},{"gt_u",28},{"le_u",29},{"ge_u",36},
    {"and",30}, {"or",31},  {"xor",32}, {"shl",33}, {"shr",34}, {"shr_u",35},
    {"load",40},{"store",41},{"load8",42},{"store8",43},
    /* i32.load16_u / i32.store16 */
    {"load16",44},{"store16",45},
    /* 46 is internal: a memory-offset prefix emitted before a load/store
     * that carries a non-zero offset operand (WASM memarg). */
    {"if",50},  {"else",51},{"end",52}, {"block",53},{"loop",54},
    {"branch",55},{"jump",56},{"call",57},{"return",58},{"select",59},
    {"fadd",60},{"fsub",61},{"fmul",62},{"fdiv",63},{"fneg",64},
    {"i2f",65}, {"f2i",66}, {"fload",67},{"fstore",68},{"fabs",69},
    {"feq",70}, {"fne",71}, {"flt",72}, {"fgt",73}, {"fle",74}, {"fge",75},
    {"fsqrt",76},{"fmin",77},{"fmax",78},
    /* memory.size / memory.grow: pages of 64 KB. */
    {"mem_size",79},{"mem_grow",80},
    {NULL,0}
};

static int find_opcode(const char* name, unsigned char* out) {
    for (int i = 0; OPS[i].name; i++)
        if (!strcmp(OPS[i].name, name)) { *out = OPS[i].code; return 1; }
    return 0;
}

/* Opcodes that carry a 4-byte arg (matches nbasm.js list). */
static int op_has_arg(const char* op) {
    return !strcmp(op,"push") || !strcmp(op,"pushf") ||
           !strcmp(op,"get")  || !strcmp(op,"set")   || !strcmp(op,"tee") ||
           !strcmp(op,"branch") || !strcmp(op,"jump") || !strcmp(op,"call");
}

/* ─── Local vector helper ─────────────────────────────────────────────── */

#define VEC_INIT_CAP 8
typedef struct { size_t len, cap, elem; } vec_hdr;
static void* vec_new(size_t e) {
    vec_hdr* h = calloc(1, sizeof(vec_hdr) + e * VEC_INIT_CAP);
    if (!h) return NULL;
    h->cap = VEC_INIT_CAP; h->elem = e;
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

/* ─── Internal types ──────────────────────────────────────────────────── */

typedef struct {
    char*          name;        /* owned */
    int            param_count;
    int            local_count;
    int            returns;
    nb_type        return_type;
    nb_type*       param_types; /* owned */
    nb_type*       local_types; /* owned */
    unsigned char* bytecode;    /* owned */
    size_t         bytecode_len;
    int            n_call_sites;
    int*           call_offsets;
    char**         call_targets; /* owned strings */

    /* Cached struct for the public accessor */
    nb_emitted_func cache;
    /* Pointer arrays for cache.call_targets (since we expose const*const) */
    const char**   call_targets_view;
} efunc;

struct nb_bytecode {
    efunc*   funcs;      /* vec of efunc */
    int32_t* globals;    /* initial values of the module's globals */
    int      n_globals;
    /* Data segments (`string` declarations): offset + owned bytes. */
    uint32_t*       data_off;
    unsigned char** data_bytes;
    int*            data_len;
    int             n_data;
};

static int resolve_global(const nb_module* m, const char* name) {
    int n = nb_module_global_count(m);
    for (int i = 0; i < n; i++) {
        const nb_global* g = nb_module_global(m, i);
        if (g && g->name && !strcmp(g->name, name)) return i;
    }
    return -1;
}

/* ─── Emission ────────────────────────────────────────────────────────── */

static void emit_byte(unsigned char** buf, size_t* len, size_t* cap,
                      unsigned char b) {
    if (*len == *cap) {
        size_t nc = *cap ? *cap * 2 : 64;
        unsigned char* nb = realloc(*buf, nc);
        if (!nb) return;
        *buf = nb; *cap = nc;
    }
    (*buf)[(*len)++] = b;
}
static void emit_u32_le(unsigned char** buf, size_t* len, size_t* cap,
                        int32_t v) {
    uint32_t u = (uint32_t)v;
    emit_byte(buf, len, cap, (unsigned char)(u & 0xFF));
    emit_byte(buf, len, cap, (unsigned char)((u >> 8) & 0xFF));
    emit_byte(buf, len, cap, (unsigned char)((u >> 16) & 0xFF));
    emit_byte(buf, len, cap, (unsigned char)((u >> 24) & 0xFF));
}

/* Resolve a `get`/`set`/`tee` operand to a local index.
 * nbasm.js searches [...params, ...locals] in that order. */
static int resolve_var(const nb_func* f, const char* name) {
    for (int i = 0; i < f->n_params; i++)
        if (!strcmp(f->params[i].name, name)) return i;
    for (int i = 0; i < f->n_locals; i++)
        if (!strcmp(f->locals[i].name, name)) return f->n_params + i;
    return -1;
}

static int resolve_const(const nb_module* m, const char* name, int32_t* out) {
    int n = nb_module_const_count(m);
    for (int i = 0; i < n; i++) {
        const nb_const* c = nb_module_const(m, i);
        if (c && c->name && !strcmp(c->name, name)) {
            *out = c->value;
            return 1;
        }
    }
    return 0;
}

static int emit_function(const nb_module* m, const nb_func* f, efunc* ef,
                         int strict) {
    /* Header */
    ef->name = strdup(f->name);
    ef->param_count = f->n_params;
    ef->local_count = f->n_locals;
    ef->returns = (f->ret != NB_T_NONE);
    ef->return_type = f->ret;
    if (f->n_params > 0) {
        ef->param_types = malloc(sizeof(nb_type) * f->n_params);
        if (!ef->param_types) return -1;
        for (int i = 0; i < f->n_params; i++)
            ef->param_types[i] = f->params[i].type;
    }
    if (f->n_locals > 0) {
        ef->local_types = malloc(sizeof(nb_type) * f->n_locals);
        if (!ef->local_types) return -1;
        for (int i = 0; i < f->n_locals; i++)
            ef->local_types[i] = f->locals[i].type;
    }

    /* Body */
    unsigned char* bc = NULL;
    size_t bc_len = 0, bc_cap = 0;
    int* call_offs = vec_new(sizeof(int));
    char** call_tgts = vec_new(sizeof(char*));

    for (int i = 0; i < f->n_insns; i++) {
        const nb_insn* in = &f->insns[i];
        unsigned char op;
        if (!find_opcode(in->mnemonic, &op)) {
            if (strict) {
                free(bc); vfree(call_offs); vfree(call_tgts);
                return -1;
            }
            /* Permissive: skip unknown opcode but ALWAYS warn so a typo
             * like "band" (real opcode is "and") doesn't silently
             * miscompile. The validator doesn't catch this; this is the
             * last gate. Module-name shows where; line shows which line. */
            const char* modname = nb_module_filename(m);
            fprintf(stderr,
                    "nb: WARNING: unknown opcode '%s' in %s::%s line=%d "
                    "— silently dropped (typo? the bytecode WILL be wrong)\n",
                    in->mnemonic ? in->mnemonic : "(null)",
                    modname ? modname : "<m>",
                    f->name ? f->name : "<f>",
                    in->line);
            continue;
        }
        /* global_get/global_set name a module global. Some sources use
         * them as a synonym for get/set on a local; honour that when no
         * global of that name exists. */
        if (op == 8 || op == 9) {
            const char* nm = (in->okind == NB_OPR_NAME) ? in->arg.nm.name : NULL;
            int gi = nm ? resolve_global(m, nm) : -1;
            if (gi < 0) {
                int li = nm ? resolve_var(f, nm) : -1;
                if (li < 0) {
                    fprintf(stderr, "nb: %s::%s line=%d: unknown global '%s'\n",
                            nb_module_filename(m) ? nb_module_filename(m) : "<m>",
                            f->name ? f->name : "<f>", in->line, nm ? nm : "");
                    if (strict) {
                        free(bc); vfree(call_offs); vfree(call_tgts);
                        return -1;
                    }
                    li = 0;
                }
                emit_byte(&bc, &bc_len, &bc_cap, (unsigned char)(op == 8 ? 3 : 4));
                emit_u32_le(&bc, &bc_len, &bc_cap, li);
            } else {
                emit_byte(&bc, &bc_len, &bc_cap, op);
                emit_u32_le(&bc, &bc_len, &bc_cap, gi);
            }
            continue;
        }

        /* Memory offset operand (`load 4`): emit a prefix the interpreter
         * adds to the address of the next memory op. */
        if (in->okind == NB_OPR_MEMARG && in->arg.i32 != 0) {
            emit_byte(&bc, &bc_len, &bc_cap, 46);
            emit_u32_le(&bc, &bc_len, &bc_cap, in->arg.i32);
        }

        emit_byte(&bc, &bc_len, &bc_cap, op);

        if (!op_has_arg(in->mnemonic)) continue;

        int32_t arg = 0;
        if (!strcmp(in->mnemonic, "call")) {
            /* Record call site, emit zero placeholder. */
            const char* target = (in->okind == NB_OPR_NAME)
                                  ? in->arg.nm.name : "";
            int off = (int)bc_len;
            void* nv1 = vpush(call_offs, &off);
            char* dup = strdup(target);
            void* nv2 = nv1 ? vpush(call_tgts, &dup) : NULL;
            if (!nv1 || !nv2) {
                free(dup);
                free(bc); vfree(call_offs); vfree(call_tgts);
                return -1;
            }
            call_offs = nv1;
            call_tgts = nv2;
            emit_u32_le(&bc, &bc_len, &bc_cap, 0);
            continue;
        }

        switch (in->okind) {
            case NB_OPR_I32:
            case NB_OPR_F32:
            case NB_OPR_MEMARG:
                arg = in->arg.i32;
                break;
            case NB_OPR_NAME: {
                const char* nm = in->arg.nm.name;
                /* For get/set/tee, resolve to local index. For push, may
                 * be a constant. Other name-arg ops were `call`, handled
                 * above. */
                if (!strcmp(in->mnemonic, "get") ||
                    !strcmp(in->mnemonic, "set") ||
                    !strcmp(in->mnemonic, "tee")) {
                    arg = resolve_var(f, nm);
                    if (arg < 0) {
                        if (strict) {
                            free(bc); vfree(call_offs); vfree(call_tgts);
                            return -1;
                        }
                        arg = 0; /* permissive */
                    }
                } else if (!strcmp(in->mnemonic, "push")) {
                    int32_t cv;
                    if (resolve_const(m, nm, &cv)) {
                        arg = cv;
                    } else {
                        if (strict) {
                            free(bc); vfree(call_offs); vfree(call_tgts);
                            return -1;
                        }
                        arg = 0;
                    }
                } else {
                    arg = 0;
                }
                break;
            }
            default:
                arg = 0;
                break;
        }
        emit_u32_le(&bc, &bc_len, &bc_cap, arg);
    }

    ef->bytecode = bc;
    ef->bytecode_len = bc_len;
    ef->n_call_sites = (int)vlen(call_offs);
    if (ef->n_call_sites > 0) {
        ef->call_offsets = malloc(sizeof(int) * ef->n_call_sites);
        ef->call_targets = malloc(sizeof(char*) * ef->n_call_sites);
        ef->call_targets_view = malloc(sizeof(const char*) * ef->n_call_sites);
        if (!ef->call_offsets || !ef->call_targets || !ef->call_targets_view) {
            vfree(call_offs); vfree(call_tgts);
            return -1;
        }
        memcpy(ef->call_offsets, call_offs, sizeof(int) * ef->n_call_sites);
        for (int i = 0; i < ef->n_call_sites; i++) {
            ef->call_targets[i] = call_tgts[i];
            ef->call_targets_view[i] = call_tgts[i];
        }
    }
    vfree(call_offs);
    vfree(call_tgts);

    /* Populate cache */
    ef->cache.name = ef->name;
    ef->cache.param_count = ef->param_count;
    ef->cache.local_count = ef->local_count;
    ef->cache.returns = ef->returns;
    ef->cache.return_type = ef->return_type;
    ef->cache.param_types = ef->param_types;
    ef->cache.local_types = ef->local_types;
    ef->cache.bytecode = ef->bytecode;
    ef->cache.bytecode_len = ef->bytecode_len;
    ef->cache.n_call_sites = ef->n_call_sites;
    ef->cache.call_offsets = ef->call_offsets;
    ef->cache.call_targets = ef->call_targets_view;
    return 0;
}

/* ─── Public API ──────────────────────────────────────────────────────── */

nb_bytecode* nb_emit_bytecode(const nb_module* m, int strict) {
    if (!m) return NULL;
    nb_bytecode* bc = calloc(1, sizeof(nb_bytecode));
    if (!bc) return NULL;
    bc->funcs = vec_new(sizeof(efunc));
    if (!bc->funcs) { free(bc); return NULL; }

    bc->n_data = nb_module_data_count(m);
    if (bc->n_data > 0) {
        bc->data_off   = calloc((size_t)bc->n_data, sizeof(uint32_t));
        bc->data_bytes = calloc((size_t)bc->n_data, sizeof(unsigned char*));
        bc->data_len   = calloc((size_t)bc->n_data, sizeof(int));
        if (!bc->data_off || !bc->data_bytes || !bc->data_len) {
            nb_bytecode_free(bc); return NULL;
        }
        for (int i = 0; i < bc->n_data; i++) {
            const nb_data* d = nb_module_data(m, i);
            bc->data_off[i] = d->offset;
            bc->data_len[i] = d->len + 1;            /* include the NUL */
            bc->data_bytes[i] = calloc(1, (size_t)d->len + 1);
            if (!bc->data_bytes[i]) { nb_bytecode_free(bc); return NULL; }
            memcpy(bc->data_bytes[i], d->bytes, (size_t)d->len);
        }
    }

    bc->n_globals = nb_module_global_count(m);
    if (bc->n_globals > 0) {
        bc->globals = calloc((size_t)bc->n_globals, sizeof(int32_t));
        if (!bc->globals) { vfree(bc->funcs); free(bc); return NULL; }
        for (int i = 0; i < bc->n_globals; i++) {
            const nb_global* g = nb_module_global(m, i);
            bc->globals[i] = g ? g->init : 0;
        }
    }

    int nf = nb_module_func_count(m);
    for (int i = 0; i < nf; i++) {
        const nb_func* f = nb_module_func(m, i);
        if (!f) continue;
        efunc ef = {0};
        if (emit_function(m, f, &ef, strict) != 0) {
            free(ef.name);
            free(ef.param_types);
            free(ef.local_types);
            free(ef.bytecode);
            free(ef.call_offsets);
            if (ef.call_targets) {
                for (int j = 0; j < ef.n_call_sites; j++) free(ef.call_targets[j]);
                free(ef.call_targets);
            }
            free((void*)ef.call_targets_view);
            if (strict) { nb_bytecode_free(bc); return NULL; }
            continue;
        }
        void* nv = vpush(bc->funcs, &ef);
        if (!nv) {
            free(ef.name);
            free(ef.param_types);
            free(ef.local_types);
            free(ef.bytecode);
            free(ef.call_offsets);
            if (ef.call_targets) {
                for (int j = 0; j < ef.n_call_sites; j++) free(ef.call_targets[j]);
                free(ef.call_targets);
            }
            free((void*)ef.call_targets_view);
            nb_bytecode_free(bc);
            return NULL;
        }
        bc->funcs = nv;
    }
    return bc;
}

void nb_bytecode_free(nb_bytecode* bc) {
    if (!bc) return;
    free(bc->globals);
    if (bc->data_bytes)
        for (int i = 0; i < bc->n_data; i++) free(bc->data_bytes[i]);
    free(bc->data_bytes); free(bc->data_off); free(bc->data_len);
    int n = (int)vlen(bc->funcs);
    for (int i = 0; i < n; i++) {
        efunc* ef = &bc->funcs[i];
        free(ef->name);
        free(ef->param_types);
        free(ef->local_types);
        free(ef->bytecode);
        free(ef->call_offsets);
        if (ef->call_targets) {
            for (int j = 0; j < ef->n_call_sites; j++) free(ef->call_targets[j]);
            free(ef->call_targets);
        }
        free((void*)ef->call_targets_view);
    }
    vfree(bc->funcs);
    free(bc);
}

int nb_bytecode_func_count(const nb_bytecode* bc) {
    return bc ? (int)vlen(bc->funcs) : 0;
}
const nb_emitted_func* nb_bytecode_func(const nb_bytecode* bc, int i) {
    if (!bc || i < 0 || i >= (int)vlen(bc->funcs)) return NULL;
    return &bc->funcs[i].cache;
}
const nb_emitted_func* nb_bytecode_find(const nb_bytecode* bc, const char* name) {
    if (!bc || !name) return NULL;
    int n = (int)vlen(bc->funcs);
    for (int i = 0; i < n; i++)
        if (!strcmp(bc->funcs[i].name, name)) return &bc->funcs[i].cache;
    return NULL;
}

/* ─── JSON serialization ──────────────────────────────────────────────── */

/* Simple growing string buffer */
typedef struct { char* buf; size_t len, cap; } sb;
static int sb_putc(sb* s, char c) {
    if (s->len + 1 >= s->cap) {
        size_t nc = s->cap ? s->cap * 2 : 256;
        char* nb = realloc(s->buf, nc);
        if (!nb) return -1;
        s->buf = nb; s->cap = nc;
    }
    s->buf[s->len++] = c;
    s->buf[s->len] = 0;
    return 0;
}
static int sb_puts(sb* s, const char* str) {
    while (*str) if (sb_putc(s, *str++)) return -1;
    return 0;
}
static int sb_printf(sb* s, const char* fmt, ...) {
    char tmp[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) return -1;
    if (n >= (int)sizeof(tmp)) {
        char* big = malloc(n + 1);
        if (!big) return -1;
        va_start(ap, fmt);
        vsnprintf(big, n + 1, fmt, ap);
        va_end(ap);
        int rc = sb_puts(s, big);
        free(big);
        return rc;
    }
    return sb_puts(s, tmp);
}
/* Write a JSON-escaped string. */
static int sb_putjsonstr(sb* s, const char* str) {
    if (sb_putc(s, '"')) return -1;
    for (const char* p = str; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '"' || c == '\\') { sb_putc(s, '\\'); sb_putc(s, c); }
        else if (c == '\n') sb_puts(s, "\\n");
        else if (c == '\r') sb_puts(s, "\\r");
        else if (c == '\t') sb_puts(s, "\\t");
        else if (c < 0x20)  sb_printf(s, "\\u%04x", c);
        else sb_putc(s, c);
    }
    return sb_putc(s, '"');
}

char* nb_bytecode_to_json(const nb_bytecode* bc) {
    if (!bc) return NULL;
    sb s = {0};
    sb_puts(&s, "{\n");
    int n = nb_bytecode_func_count(bc);
    for (int i = 0; i < n; i++) {
        const nb_emitted_func* f = nb_bytecode_func(bc, i);
        if (i > 0) sb_puts(&s, ",\n");
        sb_puts(&s, "  ");
        sb_putjsonstr(&s, f->name);
        sb_puts(&s, ": {\n    \"name\": ");
        sb_putjsonstr(&s, f->name);
        sb_printf(&s, ",\n    \"paramCount\": %d", f->param_count);
        sb_printf(&s, ",\n    \"localCount\": %d", f->local_count);
        sb_printf(&s, ",\n    \"returns\": %s", f->returns ? "true" : "false");
        sb_puts(&s, ",\n    \"returnType\": ");
        sb_putjsonstr(&s, f->returns ? nb_type_name(f->return_type) : "void");
        sb_puts(&s, ",\n    \"paramTypes\": [");
        for (int j = 0; j < f->param_count; j++) {
            if (j) sb_putc(&s, ',');
            sb_puts(&s, "\n      ");
            sb_putjsonstr(&s, nb_type_name(f->param_types[j]));
        }
        if (f->param_count) sb_puts(&s, "\n    ");
        sb_puts(&s, "]");
        sb_puts(&s, ",\n    \"localTypes\": [");
        for (int j = 0; j < f->local_count; j++) {
            if (j) sb_putc(&s, ',');
            sb_puts(&s, "\n      ");
            sb_putjsonstr(&s, nb_type_name(f->local_types[j]));
        }
        if (f->local_count) sb_puts(&s, "\n    ");
        sb_puts(&s, "]");
        sb_puts(&s, ",\n    \"bytecode\": \"");
        for (size_t j = 0; j < f->bytecode_len; j++)
            sb_printf(&s, "%02x", f->bytecode[j]);
        sb_puts(&s, "\"");
        sb_puts(&s, ",\n    \"callSites\": [");
        for (int j = 0; j < f->n_call_sites; j++) {
            if (j) sb_putc(&s, ',');
            sb_printf(&s, "\n      {\n        \"byteOffset\": %d",
                      f->call_offsets[j]);
            sb_puts(&s, ",\n        \"targetName\": ");
            sb_putjsonstr(&s, f->call_targets[j]);
            sb_puts(&s, "\n      }");
        }
        if (f->n_call_sites) sb_puts(&s, "\n    ");
        sb_puts(&s, "]\n  }");
    }
    sb_puts(&s, "\n}\n");
    return s.buf;
}

int nb_bytecode_global_count(const nb_bytecode* bc) {
    return bc ? bc->n_globals : 0;
}
int32_t nb_bytecode_global_init(const nb_bytecode* bc, int i) {
    return (bc && i >= 0 && i < bc->n_globals) ? bc->globals[i] : 0;
}

int nb_bytecode_data_count(const nb_bytecode* bc) { return bc ? bc->n_data : 0; }
int nb_bytecode_data(const nb_bytecode* bc, int i, uint32_t* off,
                     const unsigned char** bytes, int* len) {
    if (!bc || i < 0 || i >= bc->n_data) return -1;
    *off = bc->data_off[i]; *bytes = bc->data_bytes[i]; *len = bc->data_len[i];
    return 0;
}
