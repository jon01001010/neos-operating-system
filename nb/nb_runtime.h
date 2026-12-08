/* nb_runtime.h — execution backend that the kernel installs to run apps.
 *
 * This module abstracts over multiple WASM execution strategies:
 *
 *   - NB_RT_BACKEND_INTERP — uses nb_interp to execute the JSON-equivalent
 *     bytecode directly. No WASM engine needed. Default; always available.
 *
 *   - NB_RT_BACKEND_WAMR — uses WebAssembly Micro Runtime. Compiled in
 *     only when -DNB_RT_USE_WAMR is set and WAMR headers/libs are linked.
 *     Provides true WASM sandboxing and faster execution.
 *
 *   - NB_RT_BACKEND_WASMTIME — placeholder for future Wasmtime support.
 *
 * The kernel doesn't know about backends. It calls nb_runtime_load() to
 * get a handle and nb_runtime_invoke() to call functions. Per-app
 * isolation, host import wiring, and traps are handled inside the
 * runtime module.
 *
 * Host functions: same shape as nb_interp's nb_host_binding — uniform
 * native callback that pops args, pushes return value. Backends translate
 * to whatever calling convention the engine demands.
 */
#ifndef NB_RUNTIME_H
#define NB_RUNTIME_H

#include "nb_interp.h"  /* reuses nb_host_binding, nb_host_fn */
#include "nb_native.h"
#include "nb_emit_bytecode.h"
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ─── Backend identification ─────────────────────────────────────────── */

typedef enum {
    NB_RT_BACKEND_INTERP   = 0,  /* always available */
    NB_RT_BACKEND_WAMR     = 1,  /* if compiled with -DNB_RT_USE_WAMR */
    NB_RT_BACKEND_WASMTIME = 2,  /* not yet implemented */
} nb_rt_backend;

/* Returns 1 if the backend is compiled in and usable. */
int nb_runtime_backend_available(nb_rt_backend b);

/* Human-readable backend name. */
const char* nb_runtime_backend_name(nb_rt_backend b);

/* ─── Runtime instance ───────────────────────────────────────────────── */

/* A loaded program ready to execute. Owns its own copy of the bytecode
 * (or the engine instance), plus host bindings. Independent of other
 * loaded modules — sandboxing-style isolation. */
typedef struct nb_runtime nb_runtime;

/* Load NB bytecode using the specified backend. host_bindings give the
 * external functions the program may call.
 *
 * If the requested backend isn't available, falls back to INTERP and
 * sets *actual_backend to NB_RT_BACKEND_INTERP. Caller can check this
 * to know what's actually running.
 *
 * Returns NULL on hard failure. */
nb_runtime* nb_runtime_load(nb_rt_backend prefer,
                            const nb_bytecode* bc,
                            const nb_host_binding* host_bindings,
                            int n_host_bindings,
                            nb_rt_backend* actual_backend);

void nb_runtime_free(nb_runtime* rt);

/* Parking (load on demand): empty a runtime, its program, memory and
 * native code freed, the object itself kept (the kernel and the shell
 * know a module by it); calls into it then trap ("parked"). Adopt moves
 * a freshly loaded runtime's contents into an emptied one and frees the
 * fresh object: the module is back at the same address. */
void nb_runtime_park(nb_runtime* rt);
/* A runtime with no program yet, as if parked (lazy load: built at the
 * first call with nb_runtime_adopt). */
nb_runtime* nb_runtime_new_parked(void);
int  nb_runtime_parked(const nb_runtime* rt);
void nb_runtime_adopt(nb_runtime* rt, nb_runtime* fresh);

/* Which backend is actually running this instance. */
nb_rt_backend nb_runtime_backend(const nb_runtime* rt);

/* ─── Invocation ─────────────────────────────────────────────────────── */

/* Call a function by name. args is an array of n_args 32-bit slots
 * (i32 or f32 bit pattern). Returns the value (if function returns) or
 * 0 (if void) in *out_value. *trapped is set to non-zero if the call
 * trapped; trap_msg (caller-allocated, may be NULL) is filled. */
int nb_runtime_invoke(nb_runtime* rt, const char* func_name,
                      const int32_t* args, int n_args,
                      int32_t* out_value, int* out_returns,
                      int* trapped,
                      char* trap_msg, size_t trap_msg_sz);

/* List exported function names. Returns an array of borrowed C strings
 * valid until the runtime is freed. */
int nb_runtime_export_count(const nb_runtime* rt);
const char* nb_runtime_export_name(const nb_runtime* rt, int i);

/* Linear-memory access for host bridging. Host driver modules that
 * need to read/write the app's memory use these to traverse the runtime
 * abstraction. Returns 0 on success, nonzero on OOB or other error. */
int    nb_runtime_mem_read (nb_runtime* rt, uint32_t addr,
                            uint8_t* buf, size_t max_len, size_t* out_len);
int    nb_runtime_mem_write(nb_runtime* rt, uint32_t addr,
                            const uint8_t* buf, size_t len);
size_t nb_runtime_mem_size (const nb_runtime* rt);   /* the address space */
size_t nb_runtime_mem_held (const nb_runtime* rt);   /* bytes held now (4 KB granules) */
size_t nb_runtime_mem_trim (nb_runtime* rt);         /* give back what is unused; between calls only */
/* Set aside (swapcard): its globals and memory out / back (nb_interp.h) */
int    nb_runtime_state_save(nb_runtime* rt, nb_state_io write, void* u);
int    nb_runtime_state_load(nb_runtime* rt, nb_state_io read, void* u);
int    nb_runtime_mem_busy(const nb_runtime* rt);       /* being grown right now */
size_t nb_runtime_data_end (const nb_runtime* rt);   /* one past the last string constant */
size_t nb_runtime_mem_held_most(const nb_runtime* rt);

/* Grow the runtime's linear memory by `add_pages` 64KB pages. Returns the
 * previous page count on success, -1 on failure. NB addresses are offsets,
 * so module-visible pointers stay valid after a grow. */
int    nb_runtime_mem_grow (nb_runtime* rt, int add_pages);

/* Apply a module's "// memory: N" header directive. The shell loader
 * calls this just after nb_runtime_load, before any function invocation,
 * so the initial allocation honors the module's declared size. */
void   nb_runtime_set_initial_pages(nb_runtime* rt, int pages);
/* nb_program_set_mem_limits for the runtime's program. */
struct nb_mem_pool;
void   nb_runtime_set_mem_limits(nb_runtime* rt, int max_pages, struct nb_mem_pool* pool);

/* Instructions one call may execute before it traps (0 = the default). */
void nb_runtime_set_budget(nb_runtime* rt, int instructions);

/* Compile the runtime's program to native code (nb_native.h). Returns
 * the number of functions compiled, or -1 (then everything stays
 * interpreted); info (may be NULL) says what happened. */
int nb_runtime_compile_native(nb_runtime* rt, nb_native_info* info);

#ifdef __cplusplus
}
#endif
#endif
