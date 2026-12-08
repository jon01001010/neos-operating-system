/* nb_parse.h — NB source text → AST.
 *
 * NB is a stack-machine assembly. A source file is a flat sequence of
 * top-level items (metadata comments, externs, constants, globals,
 * struct decls, functions). Functions contain param/local declarations
 * followed by a flat list of opcode instructions.
 *
 * The parser is line-oriented and forgiving: unknown opcodes become
 * AST nodes anyway so downstream tools can validate or reject. Each
 * AST node carries source line/column for error reporting.
 *
 * Public API is small: parse a buffer, walk the AST, free.
 */
#ifndef NB_PARSE_H
#define NB_PARSE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ─── Value types (mirrors WASM value types) ─────────────────────────── */

typedef enum {
    NB_T_NONE = 0,  /* void / no return */
    NB_T_I32  = 1,
    NB_T_I64  = 2,
    NB_T_F32  = 3,
    NB_T_F64  = 4,
} nb_type;

const char* nb_type_name(nb_type t); /* "i32", "f32", … */
nb_type     nb_type_from_name(const char* s); /* NB_T_NONE on unknown */

/* ─── Instructions ───────────────────────────────────────────────────── */

/* Operand kind tells downstream tools how to interpret op.arg. We keep
 * the instruction itself a single 32-bit op code (the textual mnemonic
 * is preserved as a borrowed string) plus a tagged operand. The
 * validator/emitter does the semantic mapping. */
typedef enum {
    NB_OPR_NONE   = 0, /* add, sub, drop, end, return, ... */
    NB_OPR_I32    = 1, /* push N, branch N, jump N */
    NB_OPR_F32    = 2, /* pushf 3.14 (stored as raw bits in arg.i32 too) */
    NB_OPR_NAME   = 3, /* get x, set x, tee x, global_get g, call f */
    NB_OPR_MEMARG = 4, /* load / store with optional integer offset */
} nb_oper_kind;

typedef struct {
    const char*  mnemonic;   /* borrowed pointer into source buffer copy */
    nb_oper_kind okind;
    int          line;
    int          col;
    union {
        int32_t  i32;        /* for NB_OPR_I32, NB_OPR_F32 (raw bits), NB_OPR_MEMARG (offset) */
        struct {
            const char* name; /* owned string; for NB_OPR_NAME */
        } nm;
    } arg;
} nb_insn;

/* ─── Function ───────────────────────────────────────────────────────── */

typedef struct {
    const char* name;
    nb_type     type;
} nb_param;

typedef struct {
    const char* name;     /* owned */
    int         exported; /* `export func` */
    nb_type     ret;      /* NB_T_NONE if no `-> type` */

    nb_param*   params;
    int         n_params;

    nb_param*   locals;   /* same shape as params */
    int         n_locals;

    nb_insn*    insns;
    int         n_insns;

    int         line;     /* line of `func`/`export func` */
} nb_func;

/* ─── Top-level declarations ─────────────────────────────────────────── */

typedef struct {
    const char* name;
    int32_t     value; /* parsed as int; floats stored via raw bits if needed */
    int         line;
} nb_const;

typedef struct {
    const char* name;
    nb_type     type;   /* defaults to NB_T_I32 */
    int32_t     init;   /* initial value as int (or float bits) */
    int         line;
} nb_global;

typedef struct {
    const char* name;     /* function name */
    nb_type     ret;      /* NB_T_NONE if void */
    nb_type*    params;
    int         n_params;
    int         line;
    /* Parameters declared `str` (the address of a NUL-terminated string)
     * or `buf` (an address whose length in bytes is the next parameter):
     * bit i set for parameter i. They are i32s; the loader copies what
     * they point at into the called module. A parameter declared `out`
     * is an address in the caller whose length is the next parameter:
     * the callee gets room of that length in its own memory, and what it
     * writes there is copied back to the caller after the call. */
    uint32_t    str_mask;
    uint32_t    buf_mask;
    uint32_t    out_mask;
} nb_extern;

typedef struct {
    const char* name;     /* struct name */
    /* Fields collected as (name, type) pairs in flat arrays for now —
     * structs in NB are documentation-only, so this is informational. */
    const char** field_names;
    nb_type*     field_types;
    int          n_fields;
    int          line;
} nb_struct;

/* ─── Module metadata (// key: value comments) ────────────────────────── */

typedef struct {
    const char* name;        /* module name */
    const char* version;     /* "1" */
    const char* category;    /* "translate", etc. */
    const char* description;
    const char** public_fns; /* names of public functions; owned */
    int          n_public;
    const char** requires;   /* `// requires:` words; no module may name
                              * another, so `make check` refuses any */
    int          n_requires;
    int          memory;     /* declared memory pages, 0 if absent */
    const char*  init;       /* `// init: fn` — function to call once after load */
    /* Cas9 header fields describing the file itself. */
    int          cas9;       /* `// cas9: N` header version, 0 if absent */
    const char*  format;     /* `// format:` of the body: "nb", later "png", ... */
    const char*  decoder;    /* `// decoder:` what turns the body into a module */
} nb_meta;

/* A `string NAME "text"` declaration: bytes placed in linear memory at
 * `offset` (NUL-terminated) when the module is instantiated. NAME and
 * NAME_len become constants. Mirrors a WASM data segment. */
typedef struct {
    uint32_t       offset;
    const uint8_t* bytes;   /* len bytes followed by a NUL */
    int            len;
} nb_data;

/* ─── Parse errors ────────────────────────────────────────────────────── */

typedef struct {
    int   line;
    int   col;
    char* message; /* owned */
} nb_error;

/* ─── Module (the AST root) ──────────────────────────────────────────── */

typedef struct nb_module nb_module;

/* ─── Public API ─────────────────────────────────────────────────────── */

/* Parse a NUL-terminated NB source buffer. Returns NULL on hard failure
 * (OOM). Soft errors (unknown directives, malformed lines) are recorded
 * inside the module — caller should check nb_module_error_count(). */
nb_module* nb_parse(const char* source, const char* filename /* may be NULL */);

void       nb_free(nb_module* m);

/* Accessors — keep the AST opaque so the layout can evolve. */
const char*       nb_module_filename  (const nb_module*);
const nb_meta*    nb_module_meta      (const nb_module*);

int               nb_module_func_count(const nb_module*);
const nb_func*    nb_module_func      (const nb_module*, int i);
const nb_func*    nb_module_find_func (const nb_module*, const char* name);

int               nb_module_const_count (const nb_module*);
const nb_const*   nb_module_const       (const nb_module*, int i);

int               nb_module_global_count(const nb_module*);
const nb_global*  nb_module_global      (const nb_module*, int i);

int               nb_module_extern_count(const nb_module*);
const nb_extern*  nb_module_extern      (const nb_module*, int i);

int               nb_module_struct_count(const nb_module*);
const nb_struct*  nb_module_struct      (const nb_module*, int i);

int               nb_module_data_count (const nb_module*);
const nb_data*    nb_module_data       (const nb_module*, int i);

int               nb_module_error_count(const nb_module*);
const nb_error*   nb_module_error      (const nb_module*, int i);

/* Convenience: write a human-readable AST dump to a FILE* for tests. */
struct _IO_FILE; /* forward, avoid pulling in stdio.h */
void nb_dump(const nb_module* m, struct _IO_FILE* fp);

#ifdef __cplusplus
}
#endif
#endif /* NB_PARSE_H */
