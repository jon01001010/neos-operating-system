/* nb_emit_bytecode.h — emit JSON bytecode from a parsed nb_module.
 *
 * Output format matches the existing pipeline's nbasm.js: each function
 * becomes an object with paramCount, localCount, returns, returnType,
 * paramTypes, localTypes, bytecode (hex string), callSites.
 *
 * Compatible drop-in for nb2arm.js consumers.
 *
 * Bytecode opcodes. Each NB mnemonic is one WASM instruction; the
 * numbering extends the nbasm.js OPCODES table:
 *   push=1 pushf=2 get=3 set=4 tee=5 drop=6 dup=7
 *   global_get=8 global_set=9
 *   add=10 sub=11 mul=12 div=13 mod=14 div_u=15 mod_u=16
 *   eq=20 ne=21 lt=22 gt=23 le=24 ge=25 eqz=26
 *   lt_u=27 gt_u=28 le_u=29 ge_u=36
 *   and=30 or=31 xor=32 shl=33 shr=34 shr_u=35
 *   load=40 store=41 load8=42 store8=43 load16=44 store16=45
 *   memoff=46 (internal prefix: offset for the next memory op)
 *   if=50 else=51 end=52 block=53 loop=54
 *   branch=55 jump=56 call=57 return=58 select=59
 *   fadd=60 fsub=61 fmul=62 fdiv=63 fneg=64
 *   i2f=65 f2i=66 fload=67 fstore=68 fabs=69
 *   feq=70 fne=71 flt=72 fgt=73 fle=74 fge=75
 *   fsqrt=76 fmin=77 fmax=78
 *
 * Opcodes with a 4-byte little-endian arg: push, pushf, get, set, tee,
 * global_get, global_set, memoff, branch, jump, call. All others are
 * bare bytes.
 *
 * For `call`, the 4-byte field is a placeholder (zero) and a callSites
 * entry records (byteOffset, targetName) so a later linker resolves it.
 */
#ifndef NB_EMIT_BYTECODE_H
#define NB_EMIT_BYTECODE_H

#include "nb_parse.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nb_bytecode nb_bytecode;

/* Emit bytecode from a parsed module. Returns NULL on OOM or hard errors.
 * Soft errors (unknown opcodes, unresolved variable names) are recorded
 * via the parser-style nb_module_error mechanism if `strict` is 0; if
 * `strict` is 1, returns NULL on first such error. Use 0 for permissive
 * (matches nbasm.js); 1 for compile-or-die. */
nb_bytecode* nb_emit_bytecode(const nb_module* m, int strict);
void         nb_bytecode_free(nb_bytecode* bc);

/* Serialize to JSON matching nbasm.js output. Returns a malloc'd
 * NUL-terminated string the caller must free. NULL on OOM. */
char*        nb_bytecode_to_json(const nb_bytecode* bc);

/* Per-function accessors (for testing). */
int          nb_bytecode_func_count(const nb_bytecode* bc);

typedef struct {
    const char*    name;
    int            param_count;
    int            local_count;
    int            returns;        /* 0 or 1 */
    nb_type        return_type;
    const nb_type* param_types;    /* borrowed, length = param_count */
    const nb_type* local_types;    /* borrowed, length = local_count */
    const unsigned char* bytecode; /* borrowed */
    size_t         bytecode_len;
    /* Call sites (each (offset, name)). */
    int            n_call_sites;
    const int*     call_offsets;   /* borrowed */
    const char* const* call_targets; /* borrowed */
} nb_emitted_func;

/* Returns NULL on out-of-range. The pointers in the returned struct
 * remain valid as long as bc is. */
const nb_emitted_func* nb_bytecode_func(const nb_bytecode* bc, int i);
const nb_emitted_func* nb_bytecode_find(const nb_bytecode* bc, const char* name);

/* Module globals: count and initial value of each. */
int          nb_bytecode_global_count(const nb_bytecode* bc);
int32_t      nb_bytecode_global_init(const nb_bytecode* bc, int i);

/* Data segments to copy into linear memory at instantiation. */
int          nb_bytecode_data_count(const nb_bytecode* bc);
int          nb_bytecode_data(const nb_bytecode* bc, int i, uint32_t* off,
                              const unsigned char** bytes, int* len);

#ifdef __cplusplus
}
#endif
#endif
