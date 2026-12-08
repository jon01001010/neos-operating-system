/* kernel.h — NEos host kernel: module registry + dispatch + lifecycle.
 *
 * The kernel owns every module and routes every call. Nothing else in the
 * system talks to modules directly. It knows nothing about WASM, graphics,
 * or windows — those live in other modules and register themselves here.
 */
#ifndef NEOS_KERNEL_H
#define NEOS_KERNEL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ─── Value types ─────────────────────────────────────────────────────── */

typedef enum {
    WT_VOID = 0,
    WT_I32  = 1,
    WT_I64  = 2,
    WT_F32  = 3,
    WT_F64  = 4,
} wasm_type;

typedef struct {
    wasm_type t;
    union {
        int32_t  i32;
        int64_t  i64;
        float    f32;
        double   f64;
    } v;
} wasm_val;

/* ─── Module classification ───────────────────────────────────────────── */

typedef enum {
    MODULE_APP            = 0, /* WASM, sandboxed; trap → module dies, host lives  */
    MODULE_DRIVER_INPROC  = 1, /* native, trusted; crash → host dies (signal handler) */
    MODULE_DRIVER_OOP     = 2, /* native, subprocess; crash → marked degraded     */
} module_kind;

typedef enum {
    MS_LOADING  = 0,
    MS_READY    = 1,
    MS_DEGRADED = 2,  /* OOP driver crashed, may be respawning */
    MS_DEAD     = 3,  /* unrecoverable; calls return ERR_MODULE_DEAD */
} module_state;

/* ─── Error codes ─────────────────────────────────────────────────────── */

#define K_OK                  0
#define K_ERR_NO_SUCH_MODULE -1
#define K_ERR_NO_SUCH_FN     -2
#define K_ERR_DUPLICATE      -3
#define K_ERR_NOT_READY      -4
#define K_ERR_MODULE_DEAD    -5
#define K_ERR_DRIVER_CRASHED -6
#define K_ERR_BAD_ARGS       -7
#define K_ERR_TRAP           -8  /* WASM trap during app call */
#define K_ERR_OOM            -9
#define K_ERR_INTERNAL      -10
#define K_ERR_REFUSED       -11  /* the caller's clamp does not allow it */
#define K_ERR_TOO_DEEP      -12  /* calls nested too deep, or the stack nearly full */

/* Human-readable error string. Never returns NULL. */
const char* kernel_strerror(int code);

/* ─── Function signatures & native trampoline ────────────────────────── */

/* All native-side host functions use this uniform signature. The kernel
 * passes argument count and a pointer to caller-allocated values; the
 * function unpacks them itself. Result (if any) goes in *result.
 *
 * Returns K_OK on success or any K_ERR_* on failure. The function may
 * also set a thread-local error string via kernel_set_last_error().
 */
typedef int (*native_fn)(void* user, const wasm_val* args, int n_args,
                         wasm_val* result);

/* For WASM apps, the kernel stores an opaque token instead of a fn ptr.
 * The wasm-runtime module installs a callback the kernel uses to invoke
 * exported functions from inside an instance.
 */
typedef int (*wasm_invoke_fn)(void* runtime_ctx, void* instance,
                              uint32_t fn_index,
                              const wasm_val* args, int n_args,
                              wasm_val* result);

/* ─── Opaque kernel handle ────────────────────────────────────────────── */

typedef struct kernel kernel_t;

/* ─── Lifecycle ───────────────────────────────────────────────────────── */

kernel_t* kernel_create(void);
void      kernel_destroy(kernel_t* k);

/* Install the WASM invocation bridge. Called once by wasm-runtime at boot.
 * If never called, MODULE_APP calls return K_ERR_INTERNAL.
 */
void kernel_set_wasm_invoker(kernel_t* k, wasm_invoke_fn fn, void* runtime_ctx);

/* ─── Module registration ─────────────────────────────────────────────── */

/* Register a module shell. Functions are added separately. `handle` is
 * opaque kernel state — for apps it's the wasm instance, for in-proc
 * drivers it's a dlopen handle (or NULL for statically linked), for OOP
 * drivers it's a pointer to subprocess bookkeeping.
 *
 * Initial state is MS_LOADING. Caller must mark it READY when done.
 */
int kernel_register_module(kernel_t* k, const char* name, module_kind kind,
                           void* handle);

/* Add a function to a previously registered module.
 *   - For native (DRIVER_INPROC), pass fn_ptr; wasm_index is ignored.
 *   - For app (APP), pass wasm_index; fn_ptr is ignored.
 *   - For OOP, pass NULL/0; the IPC layer uses (module, fn) name lookup.
 *
 * `params` may be NULL if n_params == 0. Strings are copied internally.
 */
int kernel_register_function(kernel_t* k,
                             const char* module, const char* fn,
                             const wasm_type* params, int n_params,
                             wasm_type ret,
                             native_fn fn_ptr,
                             uint32_t wasm_index,
                             void* user);

/* Mark module ready to accept calls. */
int kernel_mark_ready(kernel_t* k, const char* name);

/* Unregister and free a module. In-flight calls finish; subsequent calls
 * return K_ERR_NO_SUCH_MODULE. Dependents get notified via callback if
 * one is installed (see kernel_set_module_event_cb).
 */
int kernel_unregister_module(kernel_t* k, const char* name);

/* ─── Dispatch (the hot path) ─────────────────────────────────────────── */

int kernel_call(kernel_t* k,
                const char* module, const char* fn,
                const wasm_val* args, int n_args,
                wasm_val* result);

/* kernel_call with a step that runs on the core that executes the call,
 * just before it, and may rewrite the arguments (the loader uses it to
 * copy a caller's buffer into the callee's memory on the callee's core).
 * For a module's function the step runs once more right after the call,
 * on the same core, with args NULL and n_args -1 (to copy back what the
 * callee wrote into an out buffer). */
typedef void (*kernel_prep_fn)(void* user, wasm_val* args, int n_args);
int kernel_call_prep(kernel_t* k,
                     const char* module, const char* fn,
                     const wasm_val* args, int n_args,
                     wasm_val* result,
                     kernel_prep_fn prep, void* prep_user);

/* ─── Calls by function name ────────────────────────────────────────────
 * A module names only the function it wants; the kernel says who
 * provides it. Returns how many modules export a function called `fn`
 * (0, 1, or more: ambiguous) and copies the first one's name into mod
 * (max bytes) when mod is not NULL. */
int kernel_provider(kernel_t* k, const char* fn, char* mod, size_t max);
/* Goes up whenever a function is registered or a module unregistered:
 * a provider looked up earlier is stale once it changed. */
uint32_t kernel_generation(kernel_t* k);
/* Changes when a module registers or leaves, a call is refused or a
 * clamp changes. Calls themselves do not move it. */
uint32_t kernel_events(kernel_t* k);

/* ─── Cores ───────────────────────────────────────────────────────────── *
 * Every NB module runs on one core at a time. The kernel places them:
 * core 0 keeps the session and drawing, a heavy module (measured, or
 * hinted with `// load: heavy`) gets a spare core to itself, and light
 * modules share the spare cores left (core 0 if none). A call into a
 * module on another core is queued there and the caller waits. */

#define K_MAX_CORES 4

/* The cores that run (ids, core 0 first). Before the others start. */
void kernel_set_cores(const int* ids, int n);
int  kernel_cores(void);
int  kernel_core_id(void);
extern volatile int g_kernel_smp;

/* Entry of a secondary core: runs the calls queued for it. */
void kernel_secondary_main(int core);
/* Run the calls queued for this core; returns how many ran. */
int  kernel_service(void);

/* The kernel lock: held by C service code, never while NB code runs.
 * Recursive. */
void kernel_lock(void);
void kernel_unlock(void);

/* One pointer per core for the loader: the module whose memory host
 * services read ("the caller"). A queued call carries its caller's. */
void** kernel_ctx_slot(void);

/* Inside a posted call: the module the call was posted to, else NULL. */
const char* kernel_posted_module(void);

/* Hints from a module's header: `// core: N` (start on core N mod the
 * number of cores; -1 none) and `// load: heavy`. */
int kernel_place(kernel_t* k, const char* name, int core_hint, int heavy_hint);
/* Keep a module on a core for good (the session, drawing: core 0). */
int kernel_pin(kernel_t* k, const char* name, int core);
int kernel_module_core(kernel_t* k, const char* name);

/* Measure and re-place modules. Cheap to call often (from core 0's idle
 * loop): it acts every couple of seconds or after a module came or went. */
void kernel_balance(kernel_t* k);

/* A call whose result is not needed. Into a module on another core it
 * is queued and this returns without waiting (at most wait_ms if the
 * module was idle); on the same core it is an ordinary call. Returns
 * K_OK, or the error of an earlier posted call that failed (once). */
int kernel_post(kernel_t* k, const char* module, const char* fn,
                const wasm_val* args, int n_args, int wait_ms);

/* Told when a posted call starts (finished 0) and ends (1), on the core
 * that runs it, with the kernel lock held. */
typedef void (*kernel_post_cb)(const char* module, int finished);
void kernel_set_post_cb(kernel_t* k, kernel_post_cb cb);

/* ─── Health & failure reporting ──────────────────────────────────────── */

void kernel_mark_degraded(kernel_t* k, const char* name, const char* reason);
void kernel_mark_dead    (kernel_t* k, const char* name, const char* reason);

module_state kernel_get_state(kernel_t* k, const char* name);

/* Module lifecycle events fire on register / ready / degraded / dead /
 * unregister. Used by shell-wm to close windows when an app traps, by
 * shell-monitor to update its display, etc.
 */
typedef enum {
    KEV_REGISTERED   = 0,
    KEV_READY        = 1,
    KEV_DEGRADED     = 2,
    KEV_DEAD         = 3,
    KEV_UNREGISTERED = 4,
} kernel_event;

typedef void (*kernel_event_cb)(void* user, kernel_event ev,
                                const char* module, const char* reason);

void kernel_set_event_cb(kernel_t* k, kernel_event_cb cb, void* user);

/* ─── Introspection ───────────────────────────────────────────────────── */

typedef struct {
    const char*  name;
    module_kind  kind;
    module_state state;
    int          n_functions;
} module_info;

typedef struct {
    const char* name;
    int         n_params;
    wasm_type   ret;
    /* params not exposed here to keep the API small; use kernel_get_signature */
} fn_info;

/* Caller-allocated buffer; pass *count = capacity, receive actual count.
 * Returns K_OK or K_ERR_BAD_ARGS if buffer too small (count is set to
 * required size).
 */
int kernel_list_modules  (kernel_t* k, module_info* out, int* count);
int kernel_list_functions(kernel_t* k, const char* module,
                          fn_info* out, int* count);

/* ─── Counting and clamps ───────────────────────────────────────────────
 * Every call is counted where it is made: for the module that makes it
 * (the one running on that core; none for C code) and for the one that
 * receives it. A clamp, checked on each call a module makes, limits it:
 * open (anything), limited (at most `budget` calls in a second; a call
 * over it fails), own (as limited if it has a budget, and no changes to
 * another module's file), hard (as own, and only the functions on its
 * allow list). A refused call returns K_ERR_REFUSED. Who is clamped how
 * is decided by a module (the guard), not here. */

#define K_CLAMP_OPEN    0
#define K_CLAMP_LIMITED 1
#define K_CLAMP_OWN     2
#define K_CLAMP_HARD    3

/* kernel_stat what: */
#define KS_OUT       0   /* calls made */
#define KS_IN        1   /* calls received */
#define KS_OUT_RATE  2   /* calls made per second, the last 5 whole seconds */
#define KS_REACH     3   /* distinct modules it has called */
#define KS_FOREIGN   4   /* changes it made to other modules' files */
#define KS_REFUSED   5   /* calls and changes its clamp refused */
#define KS_CLAMP     6   /* its clamp level */
#define KS_BUDGET    7   /* calls per second allowed (limited); 0 none */
#define KS_CORE      8   /* the core it runs on; -1 a host service on the caller's */
#define KS_LOAD      9   /* percent of a core it used, last balance period */
#define KS_HEAVY    10   /* 1 heavy, 2 pinned, 3 both */
#define KS_IN_RATE  11   /* calls received per second */
#define KS_KIND     12   /* module_kind: 0 an NB module, else a host service */
#define KS_NOW      13   /* calls made in this second so far */
#define KS_AGE      14   /* seconds since it was registered */
#define KS_ALLOW    15   /* entries on its allow list */
#define KS_ID       16   /* its entry's number: stable while it is registered */
#define KS_BORN     17   /* the second it was registered (with KS_ID: this module) */
#define KS_FAULT    18  /* its calls that stopped: a trap, out of its budget */
#define KS_COUNT    19

/* What kernel_stat tells of module `index` (kernel_list_modules order);
 * -1 if none. With index -1: the id of core `what`, -1 past the last. */
int kernel_stat(kernel_t* k, int index, int what);

/* Inside a module's function: the name of the module that called it.
 * 0, or -1 if none (the boot loop, or a host service). */
int kernel_caller(kernel_t* k, char* name, size_t max);
/* The i-th function module `index` calls most (0 the most): its name
 * into name, the count returned; -1 if there is none. */
int kernel_stat_top(kernel_t* k, int index, int i, char* name, size_t max);
int kernel_module_index(kernel_t* k, const char* name);
/* Set a module's clamp ("*": the one modules registered from now on
 * get). K_ERR_REFUSED if the caller is itself clamped. */
int kernel_clamp(kernel_t* k, const char* name, int level, int budget);
/* Add fn to the allow list ("" clears it; a name ending in '*' allows
 * every function that starts so). */
int kernel_clamp_allow(kernel_t* k, const char* name, const char* fn);
/* A module whose functions only pass a call on (host_call): calls to it
 * are not counted or clamped; the call passed on is. */
int kernel_set_relay(kernel_t* k, const char* name);
/* fn of module changes the module's own file (its header says
 * `writes: fn`): a call from another module is a change to that
 * module, counted and refused under own and hard. */
int kernel_mark_writes(kernel_t* k, const char* module, const char* fn);
/* A host service is about to change module `target`'s file for the
 * module running on this core. K_OK, or K_ERR_REFUSED: the caller is
 * outside the system and target is in another domain (a domain is where
 * changes stop), or its clamp is own or hard and target is another
 * module. `changed`: the write changes something (counted). */
int kernel_write_check(kernel_t* k, const char* target, int changed);

/* ─── Domains ───────────────────────────────────────────────────────────
 * Every module is in a domain, a 32-bit number. The defaults fail safe:
 *   0       nobody: sees no function but its own module's. Every NB
 *           module starts here, so a module nobody placed (a new load
 *           path, a bug, a cleared field) can reach nothing.
 *   system  a random number made at each boot (kernel_create, then
 *           kernel_domain_seed with a hardware random number before any
 *           module registers). The kernel's services are registered in
 *           it; the shell puts each module from the card's MODULES
 *           folder in it. It is never shown to a module: to climb in, a
 *           bug would have to guess this boot's number, not write a 0.
 *   others  one per thing from elsewhere (a module from FOREIGN, a web
 *           page, another person), made by kernel_new_domain from the
 *           tick counter, the seed and a count: never 0, never the
 *           system's, never one in use, new every boot.
 * A call by name matches only what the caller's domain can see:
 *   the system sees every function (its own domain first: a name a page
 *       also uses still means the system's); C code counts as system;
 *   domain d sees its own domain's functions and the system functions
 *       shared with d (kernel_share), and nothing else;
 *   domain 0 sees only its own module's functions.
 * A function it cannot see does not exist for it: kernel_provider does
 * not count it and a call to it is K_ERR_NO_SUCH_FN. Only the system may
 * make domains, move modules or share; anyone else gets K_ERR_REFUSED
 * (kernel_new_domain: 0). A domain is also where changes stop: outside
 * the system a module may change (kernel_write_check: footers, data
 * blocks, files) only the modules of its own domain. */
#define K_DOMAIN_NOBODY 0u
#define K_DOMAIN_NONE   0xFFFFFFFFu   /* never made; kernel_share: unshare */
#define K_DOMAIN_ALL    0xFFFFFFFEu   /* kernel_share: every domain but 0 */
#define K_SHARE_MAX     8             /* domains one function is shared with */
/* This boot's system domain (for C code only: never give it to a module). */
uint32_t kernel_system_domain(kernel_t* k);
/* A new domain's number; 0 if the caller may not make one. */
uint32_t kernel_new_domain(kernel_t* k);
/* Mix randomness into the numbers made from now on; before any module is
 * registered it also makes the system's number anew from it. */
void kernel_domain_seed(kernel_t* k, uint32_t seed);
int kernel_set_domain(kernel_t* k, const char* module, uint32_t domain);
/* The module's domain, or K_DOMAIN_NONE if there is no such module. */
/* 1 if the code calling now runs in the system's domain */
int kernel_caller_is_system(kernel_t* k);
uint32_t kernel_domain(kernel_t* k, const char* module);
/* Let domain d call module's function fn (fn in the system domain);
 * K_DOMAIN_ALL: every domain but 0; K_DOMAIN_NONE: no other domain
 * again. K_ERR_OOM past K_SHARE_MAX domains. */
int kernel_share(kernel_t* k, const char* module, const char* fn, uint32_t domain);

/* ─── Last error (thread-local, optional diagnostic) ──────────────────── */

const char* kernel_last_error(void);
void        kernel_set_last_error(const char* msg);
/* The calls in progress on every core, outermost first, as text
 * ("core 0: a.f > b.g"); "" when none. Returns the length written. */
int         kernel_call_path(char* out, int max);

#ifdef __cplusplus
}
#endif
#endif /* NEOS_KERNEL_H */
