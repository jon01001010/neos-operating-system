/* nb_parse.c — NB text → AST. Line-oriented, forgiving, ~700 lines. */

#include "nb_parse.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ─── Type names ──────────────────────────────────────────────────────── */

const char* nb_type_name(nb_type t) {
    switch (t) {
        case NB_T_NONE: return "void";
        case NB_T_I32:  return "i32";
        case NB_T_I64:  return "i64";
        case NB_T_F32:  return "f32";
        case NB_T_F64:  return "f64";
        default:        return "?";
    }
}
nb_type nb_type_from_name(const char* s) {
    if (!s) return NB_T_NONE;
    if (!strcmp(s, "i32"))  return NB_T_I32;
    if (!strcmp(s, "i64"))  return NB_T_I64;
    if (!strcmp(s, "f32"))  return NB_T_F32;
    if (!strcmp(s, "f64"))  return NB_T_F64;
    if (!strcmp(s, "void")) return NB_T_NONE;
    return NB_T_NONE;
}

/* ─── Dynamic array helper (header before pointer) ────────────────────── */

#define VEC_INIT_CAP 8

typedef struct { size_t len, cap, elem; } vec_hdr;

static void* vec_new(size_t elem) {
    vec_hdr* h = calloc(1, sizeof(vec_hdr) + elem * VEC_INIT_CAP);
    if (!h) return NULL;
    h->cap = VEC_INIT_CAP;
    h->elem = elem;
    return (char*)(h + 1);
}
static vec_hdr* vec_h(void* v) { return ((vec_hdr*)v) - 1; }
static size_t   vec_len(void* v) { return v ? vec_h(v)->len : 0; }

static void* vec_push(void* v, void* elem) {
    if (!v) return NULL;
    vec_hdr* h = vec_h(v);
    if (h->len == h->cap) {
        size_t nc = h->cap * 2;
        vec_hdr* nh = realloc(h, sizeof(vec_hdr) + h->elem * nc);
        if (!nh) return NULL;
        nh->cap = nc;
        h = nh;
        v = (char*)(h + 1);
    }
    memcpy((char*)v + h->len * h->elem, elem, h->elem);
    h->len++;
    return v;
}
static void vec_free(void* v) { if (v) free(vec_h(v)); }

/* ─── Module struct (private) ─────────────────────────────────────────── */

struct nb_module {
    char*        filename;   /* owned, may be NULL */
    nb_meta      meta;

    /* Set to 1 once we see any declaration (func/global/const/struct/extern).
     * Metadata `// key: value` comments past this point are ignored — they're
     * just user comments inside the module body. */
    int          past_header;

    /* All vectors managed by vec_*. */
    nb_func*     funcs;
    nb_const*    consts;
    nb_global*   globals;
    nb_data*     datas;       /* vec; `string` declarations */
    uint32_t     str_next;    /* next free offset in the string area */
    nb_extern*   externs;
    nb_struct*   structs;
    nb_error*    errors;

    /* Arena for owned short strings (names, identifiers). Each parse owns
     * its arena; AST string pointers borrow into it. Frees in one shot. */
    char**       arena;      /* vec of strdup'd pointers */
};

/* ─── Arena alloc + dup ───────────────────────────────────────────────── */

static const char* arena_dup(nb_module* m, const char* s, size_t n) {
    if (!s) return NULL;
    char* p = malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, s, n);
    p[n] = 0;
    void* nv = vec_push(m->arena, &p);
    if (!nv) { free(p); return NULL; }
    m->arena = nv;
    return p;
}
static const char* arena_dup_z(nb_module* m, const char* s) {
    return s ? arena_dup(m, s, strlen(s)) : NULL;
}

/* ─── Error reporting ─────────────────────────────────────────────────── */

static void parse_err(nb_module* m, int line, int col, const char* fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    nb_error e;
    e.line = line;
    e.col = col;
    e.message = strdup(buf);
    if (!e.message) return;
    void* nv = vec_push(m->errors, &e);
    if (!nv) { free(e.message); return; }
    m->errors = nv;
}

/* ─── Tokenizer (whitespace-split, comment-aware) ─────────────────────── */

/* Strips // comments, returns a writable buffer of the line contents
 * with NULs inserted between tokens; tok[i] points into it. */
typedef struct {
    char*  buf;        /* owned, modified in place */
    char*  toks[64];
    int    n;
    int    line;
    /* For metadata `// key: value` parsing we need the *raw* comment too */
    char*  raw_comment; /* may be NULL; pointer into a separate buffer */
} line_tok;

static void tokenize_line(const char* src, size_t len, int lineno, line_tok* out) {
    out->n = 0;
    out->line = lineno;
    out->raw_comment = NULL;
    out->buf = malloc(len + 1);
    if (!out->buf) return;
    memcpy(out->buf, src, len);
    out->buf[len] = 0;

    /* Find //; everything after is comment. We keep a separate copy of
     * the comment text for metadata extraction (// name: foo). */
    char* slash = strstr(out->buf, "//");
    if (slash) {
        out->raw_comment = strdup(slash); /* leak guarded by caller free */
        *slash = 0;
    }

    char* p = out->buf;
    while (*p) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;
        if (out->n >= (int)(sizeof(out->toks)/sizeof(out->toks[0]))) break;
        out->toks[out->n++] = p;
        while (*p && !isspace((unsigned char)*p)) p++;
        if (*p) { *p = 0; p++; }
    }
}
static void free_line_tok(line_tok* lt) {
    free(lt->buf);
    free(lt->raw_comment);
}

/* ─── Number / float parsing ──────────────────────────────────────────── */

static int is_int_literal(const char* s) {
    if (!s || !*s) return 0;
    const char* p = s;
    if (*p == '-' || *p == '+') p++;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
        if (!*p) return 0;
        while (*p) { if (!isxdigit((unsigned char)*p)) return 0; p++; }
        return 1;
    }
    if (!*p) return 0;
    while (*p) { if (!isdigit((unsigned char)*p)) return 0; p++; }
    return 1;
}
/* strtoll, not strtol: where long is 32 bits (the ESP32-S3) strtol stops
 * at 0x7FFFFFFF, so 0xEFCDAB89 (SHA-1's constants) came out wrong there;
 * a literal is its low 32 bits, as on the Pi */
static int32_t parse_int_literal(const char* s) {
    return (int32_t)(uint32_t)strtoll(s, NULL, 0);
}
static int is_float_literal(const char* s) {
    if (!s || !*s) return 0;
    const char* p = s;
    if (*p == '-' || *p == '+') p++;
    int saw_digit = 0, saw_dot = 0, saw_e = 0;
    while (*p) {
        if (isdigit((unsigned char)*p)) saw_digit = 1;
        else if (*p == '.' && !saw_dot && !saw_e) saw_dot = 1;
        else if ((*p == 'e' || *p == 'E') && saw_digit && !saw_e) {
            saw_e = 1;
            if (p[1] == '+' || p[1] == '-') p++;
        } else return 0;
        p++;
    }
    return saw_digit && (saw_dot || saw_e);
}
static int32_t f32_to_bits(float f) {
    int32_t r;
    memcpy(&r, &f, 4);
    return r;
}

/* ─── Metadata comment parsing ────────────────────────────────────────── */

/* Try to parse "// key: value" or "// extern <ret> <name>(<types>)" out
 * of a raw comment string. Updates module metadata. */
static void parse_meta_comment(nb_module* m, const char* raw, int line) {
    if (!raw) return;
    if (m->past_header) return; /* metadata only valid before any declaration */
    const char* p = raw;
    while (*p == '/') p++;
    while (*p == ' ' || *p == '\t') p++;
    if (!*p) return;

    /* extern decl */
    if (strncmp(p, "extern ", 7) == 0) {
        const char* q = p + 7;
        while (*q == ' ') q++;
        /* return type */
        char rt[16] = {0};
        int i = 0;
        while (*q && *q != ' ' && i < 15) rt[i++] = *q++;
        rt[i] = 0;
        nb_type ret = nb_type_from_name(rt);
        while (*q == ' ') q++;
        /* function name */
        char fn[128] = {0};
        i = 0;
        while (*q && *q != ' ' && *q != '(' && i < 127) fn[i++] = *q++;
        fn[i] = 0;
        if (!fn[0]) return;
        /* params (between parens) */
        nb_type* params = vec_new(sizeof(nb_type));
        uint32_t smask = 0, bmask = 0, omask = 0;
        if (*q == '(') {
            q++;
            while (*q && *q != ')') {
                while (*q == ' ' || *q == ',') q++;
                char pt[16] = {0};
                i = 0;
                while (*q && *q != ',' && *q != ')' && *q != ' ' && i < 15) pt[i++] = *q++;
                pt[i] = 0;
                if (pt[0]) {
                    int pi = (int)vec_len(params);
                    nb_type t = nb_type_from_name(pt);
                    if (!strcmp(pt, "str") || !strcmp(pt, "buf") || !strcmp(pt, "out")) {
                        if (pi < 32) {
                            if (pt[0] == 's')      smask |= 1u << pi;
                            else if (pt[0] == 'b') bmask |= 1u << pi;
                            else                   omask |= 1u << pi;
                        }
                        t = NB_T_I32;
                    }
                    void* nv = vec_push(params, &t);
                    if (nv) params = nv;
                }
            }
        }
        nb_extern e;
        e.name = arena_dup_z(m, fn);
        e.ret = ret;
        e.line = line;
        e.n_params = (int)vec_len(params);
        e.params = NULL;
        e.str_mask = smask;
        e.buf_mask = bmask;
        e.out_mask = omask;
        if (e.n_params > 0) {
            e.params = malloc(sizeof(nb_type) * e.n_params);
            if (e.params) memcpy(e.params, params, sizeof(nb_type) * e.n_params);
            void* nv = vec_push(m->arena, &(char*){(char*)e.params});
            if (nv) m->arena = nv;
        }
        vec_free(params);
        void* nv = vec_push(m->externs, &e);
        if (nv) m->externs = nv;
        return;
    }

    /* key: value */
    const char* colon = strchr(p, ':');
    if (!colon) return;
    size_t klen = (size_t)(colon - p);
    /* trim trailing spaces from key */
    while (klen > 0 && (p[klen-1] == ' ' || p[klen-1] == '\t')) klen--;
    const char* v = colon + 1;
    while (*v == ' ' || *v == '\t') v++;
    /* trim trailing whitespace from value */
    size_t vlen = strlen(v);
    while (vlen > 0 && (v[vlen-1] == ' ' || v[vlen-1] == '\t' ||
                        v[vlen-1] == '\n' || v[vlen-1] == '\r')) vlen--;

    char key[32] = {0};
    if (klen >= sizeof(key)) klen = sizeof(key) - 1;
    memcpy(key, p, klen);
    key[klen] = 0;

    if (!strcmp(key, "name"))           m->meta.name        = arena_dup(m, v, vlen);
    else if (!strcmp(key, "version"))   m->meta.version     = arena_dup(m, v, vlen);
    else if (!strcmp(key, "category"))  m->meta.category    = arena_dup(m, v, vlen);
    else if (!strcmp(key, "description"))m->meta.description = arena_dup(m, v, vlen);
    else if (!strcmp(key, "memory"))    m->meta.memory      = atoi(v);
    else if (!strcmp(key, "init"))      m->meta.init        = vlen ? arena_dup(m, v, vlen) : NULL;
    else if (!strcmp(key, "cas9"))      m->meta.cas9        = atoi(v);
    else if (!strcmp(key, "format"))    m->meta.format      = arena_dup(m, v, vlen);
    else if (!strcmp(key, "decoder"))   m->meta.decoder     = arena_dup(m, v, vlen);
    else if (!strcmp(key, "public") || !strcmp(key, "requires")) {
        /* Whitespace-separated list. */
        const char*** dst = (!strcmp(key, "public")) ? &m->meta.public_fns
                                                     : &m->meta.requires;
        int* ndst        = (!strcmp(key, "public")) ? &m->meta.n_public
                                                     : &m->meta.n_requires;
        const char** vec = vec_new(sizeof(const char*));
        char* tmp = malloc(vlen + 1);
        if (!tmp) { vec_free(vec); return; }
        memcpy(tmp, v, vlen);
        tmp[vlen] = 0;
        char* save = NULL;
        for (char* tok = strtok_r(tmp, " \t", &save); tok;
                  tok = strtok_r(NULL, " \t", &save)) {
            const char* s = arena_dup_z(m, tok);
            void* nv = vec_push(vec, &s);
            if (nv) vec = nv;
        }
        free(tmp);
        int n = (int)vec_len(vec);
        if (n > 0) {
            const char** copy = malloc(sizeof(const char*) * n);
            if (copy) {
                memcpy(copy, vec, sizeof(const char*) * n);
                *dst = copy;
                *ndst = n;
                /* Track for free in arena. */
                void* nv = vec_push(m->arena, &(char*){(char*)copy});
                if (nv) m->arena = nv;
            }
        }
        vec_free(vec);
    }
    /* Other keys (init, host, etc.) ignored — informational only. */
}

/* ─── Parse top-level + function body ─────────────────────────────────── */

static void parse_param_or_local(nb_module* m, line_tok* lt,
                                 nb_func* cur, int is_local) {
    if (!cur) {
        parse_err(m, lt->line, 0, "%s outside function",
                  is_local ? "local" : "param");
        return;
    }
    if (lt->n < 2) {
        parse_err(m, lt->line, 0, "%s without name",
                  is_local ? "local" : "param");
        return;
    }
    nb_param p;
    p.name = arena_dup_z(m, lt->toks[1]);
    p.type = (lt->n >= 3) ? nb_type_from_name(lt->toks[2]) : NB_T_I32;
    if (p.type == NB_T_NONE) p.type = NB_T_I32;

    if (is_local) {
        nb_param* nv = vec_push(cur->locals, &p);
        if (nv) cur->locals = nv;
    } else {
        nb_param* nv = vec_push(cur->params, &p);
        if (nv) cur->params = nv;
    }
}

/* Mnemonics that take an integer immediate. */
static int op_takes_i32(const char* op) {
    return !strcmp(op, "push")   || !strcmp(op, "branch") ||
           !strcmp(op, "jump");
}
static int op_takes_f32(const char* op) {
    return !strcmp(op, "pushf");
}
static int op_takes_name(const char* op) {
    return !strcmp(op, "get") || !strcmp(op, "set") || !strcmp(op, "tee") ||
           !strcmp(op, "global_get") || !strcmp(op, "global_set") ||
           !strcmp(op, "call");
}
static int op_takes_memarg(const char* op) {
    return !strcmp(op, "load")   || !strcmp(op, "store")   ||
           !strcmp(op, "load8")  || !strcmp(op, "store8")  ||
           !strcmp(op, "load16") || !strcmp(op, "store16") ||
           !strcmp(op, "fload")  || !strcmp(op, "fstore");
}

/* Parse ONE instruction starting at token offset *ti. Advances *ti past
 * the consumed tokens. Returns 1 on success, 0 if no instruction was
 * parsed (token wasn't a known mnemonic — caller decides what to do). */
static int parse_one_insn(nb_module* m, line_tok* lt, nb_func* cur, int* ti) {
    if (!cur) {
        parse_err(m, lt->line, 0, "instruction outside function: %s",
                  lt->toks[*ti]);
        (*ti)++;
        return 0;
    }
    nb_insn ins = {0};
    ins.line = lt->line;
    ins.col  = 0;
    ins.mnemonic = arena_dup_z(m, lt->toks[*ti]);
    if (!ins.mnemonic) {               /* out of memory: an error, not a crash */
        parse_err(m, lt->line, 0, "no memory left to read the text");
        *ti = lt->n;
        return 0;
    }
    const char* op = ins.mnemonic;
    int next = *ti + 1;

    if (op_takes_i32(op)) {
        ins.okind = NB_OPR_I32;
        if (next < lt->n && is_int_literal(lt->toks[next])) {
            ins.arg.i32 = parse_int_literal(lt->toks[next]);
            next++;
        } else if (next < lt->n) {
            /* Could be a constant name — emitter resolves; we pass through. */
            ins.okind = NB_OPR_NAME;
            ins.arg.nm.name = arena_dup_z(m, lt->toks[next]);
            next++;
        } else {
            parse_err(m, lt->line, 0, "%s missing operand", op);
        }
    } else if (op_takes_f32(op)) {
        ins.okind = NB_OPR_F32;
        if (next < lt->n && (is_float_literal(lt->toks[next]) ||
                             is_int_literal(lt->toks[next]))) {
            float f = strtof(lt->toks[next], NULL);
            ins.arg.i32 = f32_to_bits(f);
            next++;
        } else {
            parse_err(m, lt->line, 0, "pushf missing or bad operand");
        }
    } else if (op_takes_name(op)) {
        ins.okind = NB_OPR_NAME;
        if (next < lt->n) {
            ins.arg.nm.name = arena_dup_z(m, lt->toks[next]);
            next++;
        } else {
            parse_err(m, lt->line, 0, "%s missing operand", op);
        }
    } else if (op_takes_memarg(op)) {
        ins.okind = NB_OPR_MEMARG;
        /* Optional integer offset. Only consume the next token if it's
         * an int literal AND it's not also a known mnemonic (rare but
         * possible; mnemonics are alphabetic so this is moot). */
        if (next < lt->n && is_int_literal(lt->toks[next])) {
            ins.arg.i32 = parse_int_literal(lt->toks[next]);
            next++;
        } else {
            ins.arg.i32 = 0;
        }
    } else {
        ins.okind = NB_OPR_NONE;
    }

    nb_insn* nv = vec_push(cur->insns, &ins);
    if (nv) cur->insns = nv;
    cur->n_insns = (int)vec_len(cur->insns);
    *ti = next;
    return 1;
}

/* Old single-instruction-per-line wrapper for the simple call site. */
static void parse_insn(nb_module* m, line_tok* lt, nb_func* cur) {
    int ti = 0;
    while (ti < lt->n) {
        if (!parse_one_insn(m, lt, cur, &ti)) break;
    }
}

static nb_func* start_func(nb_module* m, line_tok* lt, int exported) {
    nb_func f = {0};
    f.line = lt->line;
    f.exported = exported;

    /* `func name [-> type]`  or  `export func name [-> type]` */
    int idx = exported ? 2 : 1;
    if (lt->n <= idx) {
        parse_err(m, lt->line, 0, "function declaration missing name");
        return NULL;
    }
    f.name = arena_dup_z(m, lt->toks[idx]);
    f.ret = NB_T_NONE;
    if (lt->n >= idx + 2 && !strcmp(lt->toks[idx+1], "->")) {
        if (lt->n >= idx + 3) f.ret = nb_type_from_name(lt->toks[idx+2]);
        else f.ret = NB_T_I32;
        if (f.ret == NB_T_NONE) f.ret = NB_T_I32;
    }
    f.params = vec_new(sizeof(nb_param));
    f.locals = vec_new(sizeof(nb_param));
    f.insns  = vec_new(sizeof(nb_insn));

    nb_func* nv = vec_push(m->funcs, &f);
    if (!nv) { vec_free(f.params); vec_free(f.locals); vec_free(f.insns); return NULL; }
    m->funcs = nv;
    return &m->funcs[vec_len(m->funcs) - 1];
}

static void finalize_func(nb_func* f) {
    f->n_params = (int)vec_len(f->params);
    f->n_locals = (int)vec_len(f->locals);
    f->n_insns  = (int)vec_len(f->insns);
}

/* ─── Top-level dispatcher ────────────────────────────────────────────── */

/* String area: 8 KB just below the top 16 KB of the module's declared
 * memory (the top 16 KB is reserved for cross-module buffer passing). */
#define NB_STRING_AREA 8192
#define NB_TOP_RESERVE 16384

/* 1 after reporting it, if a constant (a const or a string) of this
 * name exists already: the second would be ignored, silently, since the
 * first one found wins */
static int const_taken(nb_module* m, const char* name, size_t nl, int lineno) {
    size_t n = vec_len(m->consts);
    for (size_t i = 0; i < n; i++) {
        const char* e = m->consts[i].name;
        if (e && strlen(e) == nl && !strncmp(e, name, nl)) {
            char msg[120];
            snprintf(msg, sizeof msg, "%.*s is defined twice (first on line %d)", (int)nl, name,
                     m->consts[i].line);
            parse_err(m, lineno, 0, msg);
            return 1;
        }
    }
    return 0;
}

/* `string NAME "text"` — returns 1 if the line was a string declaration. */
static int parse_string_decl(nb_module* m, const char* line, size_t len, int lineno) {
    size_t i = 0;
    while (i < len && (line[i] == ' ' || line[i] == '\t')) i++;
    if (len - i < 7 || strncmp(line + i, "string", 6) != 0 ||
        (line[i+6] != ' ' && line[i+6] != '\t')) return 0;
    i += 6;
    while (i < len && (line[i] == ' ' || line[i] == '\t')) i++;
    size_t ns = i;
    while (i < len && line[i] != ' ' && line[i] != '\t' && line[i] != '"') i++;
    size_t nlen = i - ns;
    while (i < len && line[i] != '"') i++;
    if (nlen == 0 || nlen > 60 || i >= len) {
        parse_err(m, lineno, 0, "string needs a name and a quoted value");
        return 1;
    }
    size_t vs = ++i;
    while (i < len && line[i] != '"') i++;
    if (i >= len) { parse_err(m, lineno, 0, "unterminated string"); return 1; }
    size_t vlen = i - vs;

    m->past_header = 1;
    if (const_taken(m, line + ns, nlen, lineno)) return 1;
    int pages = m->meta.memory > 0 ? m->meta.memory : 1;
    uint32_t top = (uint32_t)pages * 65536u - NB_TOP_RESERVE;
    if (m->str_next == 0) m->str_next = top - NB_STRING_AREA;
    if (m->str_next + vlen + 1 > top) {
        parse_err(m, lineno, 0, "string area full");
        return 1;
    }

    nb_data d;
    d.offset = m->str_next;
    d.bytes  = (const uint8_t*)arena_dup(m, line + vs, vlen);
    d.len    = (int)vlen;
    void* nv = vec_push(m->datas, &d);
    if (nv) m->datas = nv;
    m->str_next += (uint32_t)vlen + 1;

    char nm[72];
    memcpy(nm, line + ns, nlen); nm[nlen] = 0;
    nb_const c;
    c.name = arena_dup_z(m, nm); c.value = (int32_t)d.offset; c.line = lineno;
    nv = vec_push(m->consts, &c); if (nv) m->consts = nv;
    memcpy(nm + nlen, "_len", 5);
    c.name = arena_dup_z(m, nm); c.value = (int32_t)vlen;
    nv = vec_push(m->consts, &c); if (nv) m->consts = nv;
    return 1;
}

static void parse_line(nb_module* m, line_tok* lt, nb_func** cur_fn) {
    if (lt->raw_comment) parse_meta_comment(m, lt->raw_comment, lt->line);
    if (lt->n == 0) return;

    const char* tok = lt->toks[0];

    /* Any of these top-level tokens means we're past the metadata header. */
    if (!strcmp(tok, "const")  || !strcmp(tok, "global") ||
        !strcmp(tok, "struct") || !strcmp(tok, "field")  ||
        !strcmp(tok, "func")   || !strcmp(tok, "export")) {
        m->past_header = 1;
    }

    if (!strcmp(tok, "const")) {
        if (lt->n < 3) { parse_err(m, lt->line, 0, "const needs name and value"); return; }
        if (const_taken(m, lt->toks[1], strlen(lt->toks[1]), lt->line)) return;
        nb_const c;
        c.name = arena_dup_z(m, lt->toks[1]);
        c.value = is_int_literal(lt->toks[2]) ? parse_int_literal(lt->toks[2])
                                               : (int32_t)atol(lt->toks[2]);
        c.line = lt->line;
        void* nv = vec_push(m->consts, &c);
        if (nv) m->consts = nv;
        return;
    }

    if (!strcmp(tok, "global")) {
        if (lt->n < 2) { parse_err(m, lt->line, 0, "global needs name"); return; }
        nb_global g;
        g.name = arena_dup_z(m, lt->toks[1]);
        g.type = NB_T_I32;
        g.init = 0;
        /* `global name 0` or `global name i32 0` or `global name f32 1.5` */
        if (lt->n >= 3) {
            nb_type t = nb_type_from_name(lt->toks[2]);
            int init_idx = 2;
            if (t != NB_T_NONE) { g.type = t; init_idx = 3; }
            if (init_idx < lt->n) {
                if (g.type == NB_T_F32 && is_float_literal(lt->toks[init_idx])) {
                    g.init = f32_to_bits(strtof(lt->toks[init_idx], NULL));
                } else {
                    g.init = parse_int_literal(lt->toks[init_idx]);
                }
            }
        }
        g.line = lt->line;
        void* nv = vec_push(m->globals, &g);
        if (nv) m->globals = nv;
        return;
    }

    if (!strcmp(tok, "struct")) {
        if (lt->n < 2) { parse_err(m, lt->line, 0, "struct needs name"); return; }
        nb_struct s = {0};
        s.name = arena_dup_z(m, lt->toks[1]);
        s.line = lt->line;
        s.field_names = NULL;
        s.field_types = NULL;
        s.n_fields = 0;
        void* nv = vec_push(m->structs, &s);
        if (nv) m->structs = nv;
        /* Fields collected as separate `field` lines below. */
        return;
    }

    if (!strcmp(tok, "field")) {
        /* Attach to last struct. Struct field declarations are
         * documentation-only in NB; we capture them but emitters ignore. */
        size_t n = vec_len(m->structs);
        if (n == 0) { parse_err(m, lt->line, 0, "field outside struct"); return; }
        if (lt->n < 2) { parse_err(m, lt->line, 0, "field needs name"); return; }
        nb_struct* s = &m->structs[n - 1];

        const char* fname = arena_dup_z(m, lt->toks[1]);
        nb_type ft = (lt->n >= 3) ? nb_type_from_name(lt->toks[2]) : NB_T_I32;
        if (ft == NB_T_NONE) ft = NB_T_I32;

        const char** new_names = realloc((void*)s->field_names,
                                  sizeof(const char*) * (s->n_fields + 1));
        nb_type* new_types = realloc(s->field_types,
                                  sizeof(nb_type) * (s->n_fields + 1));
        if (!new_names || !new_types) {
            free(new_names); free(new_types);
            return;
        }
        new_names[s->n_fields] = fname;
        new_types[s->n_fields] = ft;
        s->field_names = new_names;
        s->field_types = new_types;
        s->n_fields++;
        /* Track for free. */
        void* nv = vec_push(m->arena, &(char*){(char*)new_names});
        if (nv) m->arena = nv;
        nv = vec_push(m->arena, &(char*){(char*)new_types});
        if (nv) m->arena = nv;
        return;
    }

    if (!strcmp(tok, "func")) {
        if (*cur_fn) finalize_func(*cur_fn);
        *cur_fn = start_func(m, lt, 0);
        return;
    }
    if (!strcmp(tok, "export") && lt->n >= 2 && !strcmp(lt->toks[1], "func")) {
        if (*cur_fn) finalize_func(*cur_fn);
        *cur_fn = start_func(m, lt, 1);
        return;
    }

    /* `end` is always recorded as an opcode — block/loop/if structured
     * end. Functions end implicitly when the next top-level declaration
     * (func/export/const/global/struct) begins, or at EOF. The validator
     * reports unbalanced block/end mismatches. */
    if (!strcmp(tok, "param")) { parse_param_or_local(m, lt, *cur_fn, 0); return; }
    if (!strcmp(tok, "local")) { parse_param_or_local(m, lt, *cur_fn, 1); return; }

    /* Anything else: treat as opcode if we're in a function. */
    if (*cur_fn) {
        parse_insn(m, lt, *cur_fn);
    } else {
        parse_err(m, lt->line, 0, "unexpected token at top level: %s", tok);
    }
}

/* ─── Public entry ────────────────────────────────────────────────────── */

nb_module* nb_parse(const char* source, const char* filename) {
    if (!source) return NULL;
    nb_module* m = calloc(1, sizeof(nb_module));
    if (!m) return NULL;
    m->filename = filename ? strdup(filename) : NULL;
    m->arena   = vec_new(sizeof(char*));
    m->funcs   = vec_new(sizeof(nb_func));
    m->consts  = vec_new(sizeof(nb_const));
    m->globals = vec_new(sizeof(nb_global));
    m->datas   = vec_new(sizeof(nb_data));
    m->externs = vec_new(sizeof(nb_extern));
    m->structs = vec_new(sizeof(nb_struct));
    m->errors  = vec_new(sizeof(nb_error));
    if (!m->arena || !m->funcs || !m->consts || !m->globals || !m->externs ||
        !m->structs || !m->errors) {
        nb_free(m);
        return NULL;
    }

    nb_func* cur_fn = NULL;

    const char* p = source;
    int lineno = 1;
    while (*p) {
        const char* eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (!parse_string_decl(m, p, len, lineno)) {
            line_tok lt;
            tokenize_line(p, len, lineno, &lt);
            parse_line(m, &lt, &cur_fn);
            free_line_tok(&lt);
        }
        if (!eol) break;
        p = eol + 1;
        lineno++;
    }
    if (cur_fn) finalize_func(cur_fn);

    return m;
}

void nb_free(nb_module* m) {
    if (!m) return;
    free(m->filename);

    /* funcs: free per-function vectors */
    size_t nf = vec_len(m->funcs);
    for (size_t i = 0; i < nf; i++) {
        vec_free(m->funcs[i].params);
        vec_free(m->funcs[i].locals);
        vec_free(m->funcs[i].insns);
    }
    vec_free(m->funcs);
    vec_free(m->consts);
    vec_free(m->globals);
    vec_free(m->datas);
    vec_free(m->externs);
    vec_free(m->structs);

    /* errors: free messages first */
    size_t ne = vec_len(m->errors);
    for (size_t i = 0; i < ne; i++) free(m->errors[i].message);
    vec_free(m->errors);

    /* arena: free all allocations made via arena_dup */
    size_t na = vec_len(m->arena);
    for (size_t i = 0; i < na; i++) free(m->arena[i]);
    vec_free(m->arena);

    free(m);
}

/* ─── Accessors ───────────────────────────────────────────────────────── */

const char*    nb_module_filename(const nb_module* m) { return m ? m->filename : NULL; }
const nb_meta* nb_module_meta    (const nb_module* m) { return m ? &m->meta : NULL; }

int            nb_module_func_count(const nb_module* m) { return m ? (int)vec_len(m->funcs) : 0; }
const nb_func* nb_module_func      (const nb_module* m, int i) {
    if (!m || i < 0 || i >= (int)vec_len(m->funcs)) return NULL;
    return &m->funcs[i];
}
const nb_func* nb_module_find_func (const nb_module* m, const char* name) {
    if (!m || !name) return NULL;
    int n = (int)vec_len(m->funcs);
    for (int i = 0; i < n; i++)
        if (m->funcs[i].name && !strcmp(m->funcs[i].name, name))
            return &m->funcs[i];
    return NULL;
}

int               nb_module_const_count (const nb_module* m) { return m ? (int)vec_len(m->consts) : 0; }
const nb_const*   nb_module_const       (const nb_module* m, int i) {
    if (!m || i < 0 || i >= (int)vec_len(m->consts)) return NULL;
    return &m->consts[i];
}
int               nb_module_data_count(const nb_module* m) { return m ? (int)vec_len(m->datas) : 0; }
const nb_data*    nb_module_data      (const nb_module* m, int i) {
    if (!m || i < 0 || i >= (int)vec_len(m->datas)) return NULL;
    return &m->datas[i];
}
int               nb_module_global_count(const nb_module* m) { return m ? (int)vec_len(m->globals) : 0; }
const nb_global*  nb_module_global      (const nb_module* m, int i) {
    if (!m || i < 0 || i >= (int)vec_len(m->globals)) return NULL;
    return &m->globals[i];
}
int               nb_module_extern_count(const nb_module* m) { return m ? (int)vec_len(m->externs) : 0; }
const nb_extern*  nb_module_extern      (const nb_module* m, int i) {
    if (!m || i < 0 || i >= (int)vec_len(m->externs)) return NULL;
    return &m->externs[i];
}
int               nb_module_struct_count(const nb_module* m) { return m ? (int)vec_len(m->structs) : 0; }
const nb_struct*  nb_module_struct      (const nb_module* m, int i) {
    if (!m || i < 0 || i >= (int)vec_len(m->structs)) return NULL;
    return &m->structs[i];
}
int               nb_module_error_count (const nb_module* m) { return m ? (int)vec_len(m->errors) : 0; }
const nb_error*   nb_module_error       (const nb_module* m, int i) {
    if (!m || i < 0 || i >= (int)vec_len(m->errors)) return NULL;
    return &m->errors[i];
}

/* ─── Debug dump ──────────────────────────────────────────────────────── */

void nb_dump(const nb_module* m, struct _IO_FILE* fp_) {
    FILE* fp = (FILE*)fp_;
    if (!m || !fp) return;
    if (m->meta.name) fprintf(fp, "module: %s\n", m->meta.name);
    if (m->meta.version) fprintf(fp, "version: %s\n", m->meta.version);
    if (m->meta.memory) fprintf(fp, "memory: %d\n", m->meta.memory);
    if (m->meta.n_public > 0) {
        fprintf(fp, "public:");
        for (int i = 0; i < m->meta.n_public; i++)
            fprintf(fp, " %s", m->meta.public_fns[i]);
        fprintf(fp, "\n");
    }
    if (m->meta.n_requires > 0) {
        fprintf(fp, "requires:");
        for (int i = 0; i < m->meta.n_requires; i++)
            fprintf(fp, " %s", m->meta.requires[i]);
        fprintf(fp, "\n");
    }
    int nc = (int)vec_len(m->consts);
    for (int i = 0; i < nc; i++)
        fprintf(fp, "const %s = %d\n", m->consts[i].name, m->consts[i].value);
    int ng = (int)vec_len(m->globals);
    for (int i = 0; i < ng; i++)
        fprintf(fp, "global %s : %s = %d\n", m->globals[i].name,
                nb_type_name(m->globals[i].type), m->globals[i].init);
    int ne = (int)vec_len(m->externs);
    for (int i = 0; i < ne; i++) {
        fprintf(fp, "extern %s %s(", nb_type_name(m->externs[i].ret),
                m->externs[i].name);
        for (int j = 0; j < m->externs[i].n_params; j++)
            fprintf(fp, "%s%s", j ? "," : "",
                    nb_type_name(m->externs[i].params[j]));
        fprintf(fp, ")\n");
    }
    int nf = (int)vec_len(m->funcs);
    for (int i = 0; i < nf; i++) {
        const nb_func* f = &m->funcs[i];
        fprintf(fp, "%sfunc %s -> %s\n",
                f->exported ? "export " : "", f->name, nb_type_name(f->ret));
        for (int j = 0; j < f->n_params; j++)
            fprintf(fp, "  param %s : %s\n", f->params[j].name,
                    nb_type_name(f->params[j].type));
        for (int j = 0; j < f->n_locals; j++)
            fprintf(fp, "  local %s : %s\n", f->locals[j].name,
                    nb_type_name(f->locals[j].type));
        for (int j = 0; j < f->n_insns; j++) {
            const nb_insn* in = &f->insns[j];
            fprintf(fp, "  %s", in->mnemonic);
            switch (in->okind) {
                case NB_OPR_NONE: break;
                case NB_OPR_I32:  fprintf(fp, " %d", in->arg.i32); break;
                case NB_OPR_F32:  fprintf(fp, " 0x%08x(bits)", in->arg.i32); break;
                case NB_OPR_NAME: fprintf(fp, " %s", in->arg.nm.name); break;
                case NB_OPR_MEMARG: fprintf(fp, " offset=%d", in->arg.i32); break;
            }
            fprintf(fp, "\n");
        }
    }
    int nerr = (int)vec_len(m->errors);
    if (nerr > 0) {
        fprintf(fp, "ERRORS (%d):\n", nerr);
        for (int i = 0; i < nerr; i++)
            fprintf(fp, "  line %d: %s\n", m->errors[i].line, m->errors[i].message);
    }
}
