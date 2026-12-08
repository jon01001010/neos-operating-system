/* nb_validate.h — semantic checks on a parsed nb_module.
 *
 * The validator does not modify the AST. It produces a separate list of
 * issues, each tagged with a severity. Emitters may choose to refuse
 * compilation on errors but accept warnings.
 *
 * Categories of checks performed:
 *   - Module: duplicate function names; global type sanity.
 *   - Per-function:
 *       * call resolution (extern or local function exists)
 *       * call arity (enough values on stack)
 *       * call argument type mismatches (i32/f32/f64 conversions needed)
 *       * set/store type mismatches against declared local/global type
 *       * arithmetic on wrong type (e.g., add with f32 on stack)
 *       * branch/jump label within current block depth
 *       * end without matching block/loop/if
 *       * if/else leaving different stack depths
 *       * unreachable code after return
 *       * unbalanced blocks at function end
 *       * stack depth mismatch with declared return type
 *       * return value type mismatch with declared type
 *
 * Symbolic stack tracking is best-effort — it understands all opcodes
 * the HTML asm() understands, and falls back to "unknown" type for ops
 * whose result type we can't easily infer. Unknown values still count
 * for arity purposes; only type-specific checks are skipped.
 */
#ifndef NB_VALIDATE_H
#define NB_VALIDATE_H

#include "nb_parse.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NB_SEV_INFO    = 0,
    NB_SEV_WARNING = 1,
    NB_SEV_ERROR   = 2,
} nb_severity;

typedef struct {
    nb_severity sev;
    const char* func;     /* function name, NULL for module-level */
    int         line;     /* source line, 0 if not localized */
    char*       message;  /* owned */
} nb_issue;

#include "nb_interp.h"     /* nb_host_binding */

typedef struct nb_validation nb_validation;

/* Run validation. Returns NULL only on OOM. The validation owns its
 * issue list; the input module is not modified or referenced after
 * the call returns (you can free it). String pointers in nb_issue.func
 * are duplicated internally. */
nb_validation* nb_validate(const nb_module* m);
/* The same, knowing functions the loader gives every module without an
 * extern line (the shell's host functions, as an nb_host_binding list:
 * name, n_params, returns): a call to one is not "unknown", and is
 * checked with its parameter count. */
nb_validation* nb_validate_known(const nb_module* m, const nb_host_binding* known, int n_known);
void           nb_validation_free(nb_validation* v);

int               nb_validation_count(const nb_validation* v);
const nb_issue*   nb_validation_issue(const nb_validation* v, int i);

/* Convenience counters by severity. */
int nb_validation_error_count  (const nb_validation* v);
int nb_validation_warning_count(const nb_validation* v);

/* Pretty-print to a FILE*. */
struct _IO_FILE;
void nb_validation_dump(const nb_validation* v, struct _IO_FILE* fp);

#ifdef __cplusplus
}
#endif
#endif /* NB_VALIDATE_H */
