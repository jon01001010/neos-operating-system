/* nb_interp.h — direct interpreter for nb_bytecode (the JSON-equivalent
 * bytecode produced by nb_emit_bytecode and consumed by nb2arm.js).
 *
 * Purpose: a working "load NB and run it" path with no external deps.
 * Useful as a reference implementation, for testing, and as the simplest
 * runtime backend in the kernel's runtime-module taxonomy.
 *
 * Stack-machine semantics:
 *   - A value stack of 32-bit slots. i32 and f32 share width; f32 values
 *     are stored as their IEEE-754 bit pattern in an i32 slot.
 *   - A locals frame containing params followed by locals. params are
 *     passed in via nb_interp_call.
 *   - block / loop / if implemented via a control stack tracking where
 *     `branch N`, `jump N`, and `end` should transfer control.
 *
 * Host functions are registered by name with a uniform native callback.
 * The interpreter does not depend on the kernel; the kernel can wire
 * itself up via this callback if desired.
 */
#ifndef NB_INTERP_H
#define NB_INTERP_H

#include "nb_emit_bytecode.h"
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ─── Linked program (multiple functions, all calls resolved) ────────── */

/* The linker resolves callSites: each (offset, targetName) pair becomes
 * a 4-byte index baked into the bytecode at that offset. The index is
 * negative for host calls (with the host import index) or non-negative
 * for local function calls. We use the convention: high bit set means
 * host import, low 31 bits are the index into the host table. */
#define NB_HOST_BIT 0x80000000u

/* Most nested block/loop/if levels a function may have. The interpreter
 * keeps them in a fixed array; the checker refuses deeper nesting, and
 * the interpreter traps on it too. */
#define NB_MAX_NEST 32

typedef int (*nb_host_fn)(void* user, int32_t* stack, int* sp);
/* Host function: pops args from stack[*sp - n_params .. *sp - 1],
 * adjusts *sp accordingly, optionally pushes a return value (incrementing
 * *sp). Returns 0 on success, non-zero on trap. */

typedef struct {
    const char*  name;
    int          n_params;
    int          returns;     /* 0 or 1 */
    nb_host_fn   fn;
    void*        user;
} nb_host_binding;

typedef struct nb_program nb_program;

/* Build a runnable program from emitted bytecode. Resolves call sites
 * against the local function set first; any unresolved name is looked up
 * against the host_bindings array; if still unresolved, returns NULL.
 *
 * The returned program owns its own copy of the bytecode and metadata,
 * so the input nb_bytecode may be freed after this returns. */
nb_program* nb_program_link(const nb_bytecode* bc,
                            const nb_host_binding* host_bindings,
                            int n_host_bindings);

void nb_program_free(nb_program* prog);

/* ─── Interpreter state ──────────────────────────────────────────────── */

typedef struct {
    /* Limits (caller may set; defaults applied if zero) */
    int   stack_capacity;   /* default 1024 */
    int   call_depth_max;   /* default 256 */
    int   instructions_max; /* 0 = unlimited; otherwise trap after N steps */

    /* Diagnostic */
    char  trap_msg[256];    /* filled on trap */
} nb_interp_opts;

/* Result of a top-level call. */
typedef struct {
    int       trapped;     /* non-zero on trap or limit */
    int       returns;     /* 1 if function had return value */
    int32_t   value;       /* return value if returns; raw 32-bit slot */
    int       insn_count;  /* instructions executed */
} nb_interp_result;

/* Run a function by name. Args are pushed in order (first arg = first
 * pushed). Returns success/trap status in result.trapped. */
nb_interp_result
nb_interp_call(nb_program* prog, const char* func_name,
               const int32_t* args, int n_args,
               nb_interp_opts* opts /* may be NULL */);

/* ─── Linear memory access ───────────────────────────────────────────
 *
 * Each nb_program has a single linear memory (see nb_interp.c for the
 * default size). These let the outside world read and write it, which
 * is needed to bridge host-function calls into/out of the program's
 * address space. */
int nb_program_mem_read(nb_program* prog, uint32_t addr,
                        uint8_t* buf, size_t max_len, size_t* out_len);
int nb_program_mem_write(nb_program* prog, uint32_t addr,
                         const uint8_t* buf, size_t len);
size_t nb_program_mem_size(const nb_program* prog);

/* Grow the address space by add_pages 64KB pages (nothing is held
 * until touched). Returns previous page count on success, -1 on
 * failure. */
int nb_program_mem_grow(nb_program* prog, int add_pages);

/* Memory is held in 4 KB granules, grown when an access first reaches
 * past what is held (never past the address space nb_program_mem_size
 * gives), and unheld memory reads as zero. What is held now, the most
 * it ever held, and giving back what is held but unused (the room kept
 * above, all-zero granules at the end): only between calls. */
size_t nb_program_mem_held(const nb_program* prog);
size_t nb_program_mem_held_most(const nb_program* prog);
size_t nb_program_mem_trim(nb_program* prog);
/* One past the last byte of the data (string constants), 0 if none. */
size_t nb_program_data_end(const nb_program* prog);
/* dst's memory made the same as src's (tests). */
int nb_program_mem_copy(nb_program* dst, const nb_program* src);
/* Asked before any program's memory grows by `add` bytes: 0 yes, else
 * no (the device keeps a reserve; NULL: always yes). */
void nb_set_mem_room(int (*fn)(size_t add));
/* SET ASIDE (swapcard, 2026-12-05): a module's state (its globals and the
 * memory it holds) written out, so the module can be freed (parked) and
 * built again later with the state read back instead of its init run.
 * io moves n bytes (0 ok); u is the caller's. Load fails (< 0: which
 * check, -2 .. -11; -12: no memory for it now, the state still good) if the
 * program is not the one saved (globals, memory layout); then nothing
 * the module sees changed. Between calls only. */
typedef int (*nb_state_io)(void* u, void* buf, size_t n);
int  nb_program_state_save(nb_program* prog, nb_state_io write, void* u);
int  nb_program_state_load(nb_program* prog, nb_state_io read, void* u);
/* the program being grown now (its memory must not be freed meanwhile) */
const nb_program* nb_mem_busy(void);

/* Declare initial page count (from the // memory: N header). Must be
 * called before the first ensure_memory / first call into the program. */
void nb_program_set_initial_pages(nb_program* prog, int pages);

/* Memory limits for one module: at most max_pages 64 KB pages (0: the
 * global NB_MAX_PAGES), and, with a pool, all modules sharing that pool
 * together at most pool->max pages (the shell gives every module outside
 * the system's domain one pool). Set right after the program is made. */
typedef struct nb_mem_pool { int used, max; } nb_mem_pool;
void nb_program_set_mem_limits(nb_program* prog, int max_pages, nb_mem_pool* pool);

/* Memory base offset for load/store addressing. Default 0 (absolute).
 * The kernel uses this to give each desktop slot its own per-instance
 * memory region within the same module's memory page. */
void     nb_program_set_mem_base(nb_program* prog, uint32_t base);
uint32_t nb_program_get_mem_base(const nb_program* prog);

#ifdef __cplusplus
}
#endif
#endif
