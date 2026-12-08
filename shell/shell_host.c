/* shell_host.c — shell integration scaffold. */

#include "shell_host.h"
#include "export_scan.h"
#include <stdarg.h>
#include <stddef.h>
#include "nb_parse.h"
#include "nb_validate.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"
#include "nb_runtime.h"
#include "host_log.h"
#include "host_mem.h"
#include "host_time.h"
#include "host_dispatch.h"
#include "host_kreg.h"
#include "host_genesis.h"
#include "host_stubs.h"
#include "host_plan.h"
#include "host_draw.h"
#include "host_audio.h"
#include "host_input.h"
#include "host_persist.h"
#include "host_clipboard.h"
#include "host_sys.h"
#include "fat.h"
#include "pi_mailbox.h"
#include "pi_block.h"

/* What the last load from source did, for host_load_last: the module's
 * name, a message (why it failed, or that it loaded) and the NB text. */
static char g_load_name[64], g_load_msg[200];
/* The next load from source is temporary (host_run_source). */
static int g_load_temp;
static const char* g_load_nb = "";

#include "arch.h"
#include "pi_kbd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The module whose memory host services read and write: the module that
 * is running. One per core, kept by the kernel (a call queued to another
 * core carries its caller's). */
#define g_primary_rt (*(nb_runtime**)kernel_ctx_slot())

/* Goes up every time any module's footer, saved data or text changes.
 * host_dirty_seq() lets the desktop notice and redraw: any change that
 * will be saved is also shown. */
static int g_dirty_seq;

/* ─── App registry ────────────────────────────────────────────────── */

/* Parameters a module's footer can hold: the shared set (cas10.nb's data
 * block defaults, 63 today) and the module's own after it (13 at most today). */
#define CAS10_MAX 96
/* The longest value, with its 0: a 16x16 icon_map (64 hex digits) fits. */
#define CAS10_VAL 80
#define DATA_MAX  12
#define DATA_BLOCK_MAX 32768   /* only a buffer size for reads in tests; blocks have no cap */
/* The footer's `changed:` line: what changed while NEos ran (see
 * "Updates" below), space-separated keys and block:NAME. */
#define CHG_MAX   512

/* One footer parameter. The key and value point into one shared pool of
 * texts (c10_str): the same text in many footers ("0", "auto", every
 * cas10.nb default) is held once, so a module's footer costs a few
 * bytes a key, not 105. */
typedef struct {
    const char* key;
    const char* val;
    char        dflt;           /* received from cas10.nb, not the module's own */
} c10_ent;

typedef struct {
    char*         name;
    nb_module*    mod;
    nb_bytecode*  bc;
    nb_runtime*   rt;
    int           has_tick;
    int           has_init;
    char*         init_fn;      /* function to call once after load, or NULL */
    int           init_held;    /* not a system module: init waits for its first call */
    int           inited;
    /* Cas10: the footer of the module's file. Parameters are kept here
     * while the module is loaded and written to storage when dirty. */
    c10_ent*      c10;          /* grown as keys come (c10_put): no fixed table */
    int           n_c10;
    int           cap_c10;
    int           c10_dirty;
    int           c10_gen;      /* g_shared_gen when c10 was last put in order */
    /* What changed in the footer and the saved data blocks while NEos
     * ran: footer keys and "block:NAME", space-separated. Written as the
     * footer's last line, `changed:`, and read by an update's merge. A
     * file without that line (written before NEos kept it) is "legacy":
     * all its values count as the user's; once something is recorded the
     * line says so with a first token `*`. */
    char          chg[CHG_MAX];
    int           chg_legacy;
    char*         src;          /* the module's text as loaded (owned) */
    int           src_dirty;    /* text not yet written to a file */
    int           temp;         /* run from the IDE: never saved, gone when its window closes */
    char          fname[13];    /* its file in the card's module folder, "" if none */
    const char*   dir;          /* that folder: MODULES, or FOREIGN for a module
                                   from elsewhere (NULL: MODULES) */
    /* Data blocks: named text stored in the file before the footer
     * ("// data NAME" ... "// end NAME", one "//| " line per line of
     * text). The footer's `data` parameter lists their names. */
    struct {
        char name[24]; char* text; int len; int dirty;
        /* a large block is not held in memory: it stays in the module's
         * file on the card (lazy), and is read a range at a time. Its
         * lines are all `lw` characters but the last (`last`); `foff` is
         * where its first "//| " line starts in the file, `fspan` how
         * many bytes of the file its lines take. */
        int lazy; uint32_t foff, fspan; int lw, last, lines;
    } blk[DATA_MAX];
    int           n_blk;
    /* Function name table for the wasm_index → name mapping. Populated
     * at load time when we register the app's exports with the kernel. */
    char**        fn_names;
    int           n_fn_names;
    int           cap_fn_names;
    /* Per-app extern trampoline contexts (for cross-module calls not
     * in the shared host-bindings table). Each holds strdup'd mod+fn. */
    void**        extern_ctxs;
    int           n_extern_ctxs;
    /* Buffer-bridge bump pointer. Cross-module calls that pass (addr,len)
     * pairs need the host to copy bytes from caller's memory into this
     * module's memory before dispatch (so the callee's load8 sees the
     * right data). Allocations come from a reserved high region; bridge_hwm
     * tracks the next free offset and wraps after bridge_top. The region
     * is sized at load time as min(16KB, total_memory/4). */
    uint32_t      bridge_base;     /* first byte of bridge region */
    uint32_t      bridge_top;      /* one past last byte (wrap target) */
    uint32_t      bridge_hwm;      /* next free byte */
    /* Load on demand: parked = only its text, footer, blocks and
     * functions are held; the next call builds it again (app_wake). */
    int           parked;
    int           aside;        /* parked with its state on the card (SWAP/), read back at wake */
    /* parked with only its header in src: the rest of the text is read
     * again from its file when it is needed (app_src_full) */
    int           src_cut;
    int           blk_cut;      /* its blocks' text too (read back by data_find) */
    /* the load table (MODULES/INDEX.TXT): its exported functions as the
     * table writes them (kept until the table is written at boot), its
     * file's size, and where its entry starts in the table (+1; 0 none) */
    char*         idx_ex;
    uint32_t      idx_size;
    uint32_t      idx_off;
    /* lazy load (2026-12-06): registered from a scan of its export lines
     * only; 1 not yet checked, parsed or linked (done at its first wake),
     * 2 the checker refused it then */
    int           lazy;
    int           depth;           /* calls into it under way */
    uint32_t      last_use;        /* g_use_tick at its last call */
    int32_t       last_ms;         /* the time of its last call (set aside only after aside_after s) */
    int           foreign;         /* loaded from FOREIGN (memory limits) */
} app_t;
static void c10_free(app_t* a);
static void idx_stale(shell_t* sh, app_t* a);
static int next_word(const char** pp, char* out, int max);

/* ─── Shell state ─────────────────────────────────────────────────── */

struct shell_t {
    shell_config   cfg;
    kernel_t*      k;

    /* Loaded apps: one block each (about 11 KB), never moved; the table
     * of pointers grows. (One table of app_t that doubled needed one
     * free block of 128 x 11 KB for the 65th module: on the watch with a
     * full card it failed and every later module "did not load".) */
    app_t**        apps;
    int            n_apps;
    int            cap_apps;
    app_t**        pools;       /* the blocks the entries are in */
    int            n_pools;
    int            pool_left;   /* entries not yet handed out in the last */

    /* Global wasm_index → (app, fn_name) mapping. Kernel assigns
     * sequential wasm_index to each function we register; we keep a
     * matching table for the invoker to dispatch through.
     *
     * Note: this map must be consulted *only* with the (app, index)
     * pair since the index is per-app; the kernel tracks the
     * instance pointer already. */
    /* Simpler approach: store the lookup in each app (fn_names above)
     * and have the invoker route by comparing instance. */

    /* The card's FAT volume, where modules live as .nb files. NULL when
     * there is no card: then nothing can be saved. */
    fat_fs*        card;

    /* Host-driver extern bindings. Each (name, n_params, returns)
     * tuple is a trampoline that routes to kernel_call. These are
     * shared across all loaded apps — nb_runtime_load takes them as
     * input per app. We cache them here so we don't rebuild each
     * time. */
    nb_host_binding* host_bindings;
    int              n_host_bindings;
};

static void cas10_parse(app_t* a, const char* text);
static void data_load(app_t* a, const char* src);
static size_t code_length(const char* src);
#define INDEX_FILE    "INDEX.TXT"
#define CARD_DIR      "MODULES"
/* Modules from elsewhere (a download, a page, another person's file).
 * Each one is loaded into a domain of its own (kernel.h "Domains"), new
 * every boot, and saves back here; host_mod_trust moves one into
 * MODULES, the system domain. A module's domain is never read from its
 * own file: a module can change its own footer. */
#define FOREIGN_DIR   "FOREIGN"
#define app_dir(a)    ((a)->dir ? (a)->dir : CARD_DIR)
/* 1 while a FOREIGN file is being loaded: its module gets a domain of
 * its own when it registers (shell_load_nb_source) */
static int g_load_foreign;
/* set while the forge loads text (host_load_source / host_run_source):
 * such a module starts in a domain of its own, is saved in FOREIGN, and
 * may replace any module but one that says unload: no */
static int g_load_forge;
/* set while host_replace_source loads: a system module may be replaced
 * (the agent's write/edit, after the person said yes); never one whose
 * header says unload: no */
static int g_load_replace;
/* A hardware random number (arch/arm64/arch.c reads the SoC's RNG); 0
 * where there is none. Seeds the kernel's domain numbers. */
__attribute__((weak)) uint32_t arch_random32(void) { return 0; }
/* set while a module is loaded from its file on the card: only then can
 * a large block be left in the file */
static int g_lazy_ok;
/* the card, for reading lazy blocks */
static fat_fs* g_fat;
/* a block of more than this many bytes of text stays in the file */
#define LAZY_MIN (64 * 1024)
static int shell_host_bridge_str(const char* target_module, const uint8_t* bytes, uint32_t len, uint32_t* out_addr);
static int source_module_name(const char* src, char* out, size_t max);
static void boot_tick(void);          /* the boot module told: one more module */
static void boot_close(void);
/* loading the modules that start first: they are used at once, so not
 * parked as they load (built once, not twice) */
static int g_loading_first;
static const char* cas10_get(const app_t* a, const char* key);
static void cas10_set(app_t* a, const char* key, const char* val);
/* 1 when module `name` is in the system's domain (MODULES), 0 for a
 * module of a domain of its own (FOREIGN, the forge). */
static int is_system(shell_t* sh, const char* name) {
    return name && kernel_domain(sh->k, name) == kernel_system_domain(sh->k);
}

/* ─── Generic trampoline ──────────────────────────────────────────── */

/* Each host extern gets a tiny ctx that remembers the target
 * kernel module + fn name + arity + returns flag. The trampoline
 * pops arity arguments from the interp stack, calls through the
 * kernel, and pushes the return value if any. This is the polish
 * over module 9/10/11's per-call hand-written trampolines. */

typedef struct {
    shell_t*    sh;
    const char* mod;      /* owning module; NULL until first call (lazy) */
    const char* fn;
    int         n_params;
    int         returns;
    /* For lazily bound externs: the declaring module's name (for
     * messages). */
    const char*  self;
    /* The kernel's generation when mod was looked up: when modules come
     * or go it changes, and the provider is looked up again (a cached
     * one could be a module that took the name while the real one was
     * out). */
    uint32_t     gen;
    /* 1 once a cut at BRIDGE_MAX was said on the log (once per extern
     * line, not on every call of a stream). */
    int          cut_said;
    /* 1 once a refused call (an argument that could not be copied) was
     * said on the log. */
    int          bad_said;
    /* Arguments that point into the caller's memory, from the extern
     * line: `str` (NUL-terminated) and `buf` (its length is the next
     * argument) are copied into the callee; `out` (its length is the
     * next argument) is room in the callee copied back after the call. */
    uint32_t     str_mask;
    uint32_t     buf_mask;
    uint32_t     out_mask;
} extern_ctx;

/* Look a function up by name across every registered module and report
 * its parameter count and whether it returns a value. */
/* Big enough for every module the kernel can hold (K_MAX_MODULES) and the
 * functions of the largest module. Static: lookups run under the kernel
 * lock (and at load time, on one core). */
#define RESOLVE_MAX_MODS 1024
#define RESOLVE_MAX_FNS  4096
static int find_signature(shell_t* sh, const char* fn, int* n_params, int* returns) {
    static module_info mods[RESOLVE_MAX_MODS];
    static fn_info fns[RESOLVE_MAX_FNS];
    int n_mods = RESOLVE_MAX_MODS;
    if (kernel_list_modules(sh->k, mods, &n_mods) != K_OK) return 0;
    for (int m = 0; m < n_mods; m++) {
        int n = RESOLVE_MAX_FNS;
        if (kernel_list_functions(sh->k, mods[m].name, fns, &n) != K_OK) continue;
        for (int f = 0; f < n; f++) {
            if (!strcmp(fns[f].name, fn)) {
                *n_params = fns[f].n_params;
                *returns = fns[f].ret != WT_VOID;
                return 1;
            }
        }
    }
    return 0;
}

/* Find the module that exports `fn`: the one module that has it. A name
 * that more than one module provides is refused (said on serial): calls
 * name only the function. */
static const char* resolve_owner(shell_t* sh, const extern_ctx* ec) {
    static char owner[64];
    int n = kernel_provider(sh->k, ec->fn, owner, sizeof owner);
    if (n > 1) {
        fprintf(stderr, "shell: %s calls '%s', which %d modules provide (%s, ...): refused\n",
                ec->self ? ec->self : "?", ec->fn, n, owner);
        return NULL;
    }
    return n == 1 ? owner : NULL;
}

/* Forward decls — extern_tramp uses these but they're defined further down. */
static app_t* find_app_by_name(shell_t* sh, const char* name);
static int app_wake(shell_t* sh, app_t* a);
#ifdef NEOS_MEM_TRACE
static void mt_scan(app_t* a);
static void mt_note_park(app_t* a);
static void mt_note_wake(app_t* a);
#endif
static uint32_t g_use_tick;            /* counts calls: who was used last */
static int g_waking;                   /* quiet native-compile lines while waking */

/* Buffer-bridge: buffers copied out of the caller's memory on its core,
 * written into the callee's bridge region on the callee's core (as the
 * kernel's prep step, so no core writes into a module running elsewhere).
 * An `out` buffer is room in the callee's bridge region; after the call
 * (the prep step again, n_args -1, still on the callee's core) what the
 * callee wrote there is copied into buf[], and the caller's core writes
 * it into the caller's memory when the call has returned. */
#include "bridge_core.h"
typedef struct {
    shell_t*    sh;
    const char* callee;
    bridge_core c;
} bridge_job;

/* Module memory for bridge_core.h: 0 when all n bytes were read/written. */
static int br_rd(void* rt, uint32_t a, uint8_t* out, uint32_t n) {
    size_t got = 0;
    return nb_runtime_mem_read((nb_runtime*)rt, a, out, n, &got) != 0 || got != n;
}
static int br_wr(void* rt, uint32_t a, const uint8_t* s, uint32_t n) {
    return nb_runtime_mem_write((nb_runtime*)rt, a, s, n) != 0;
}

static void bridge_prep(void* user, wasm_val* args, int n_args) {
    bridge_job* j = (bridge_job*)user;
    app_t* callee = find_app_by_name(j->sh, j->callee);
    if (callee && callee->parked && n_args >= 0) app_wake(j->sh, callee);
    if (n_args < 0) {                       /* after the call */
        if (callee && callee->bridge_top) bridge_take(&j->c, br_rd, callee->rt);
        else j->c.n = 0;
        return;
    }
    int32_t a[32];
    int na = n_args < 32 ? n_args : 32;
    for (int i = 0; i < na; i++) a[i] = args[i].v.i32;
    int has = callee && callee->bridge_top;
    bridge_put(&j->c, a, na, has, has ? &callee->bridge_hwm : NULL,
               has ? callee->bridge_base : 0, has ? callee->bridge_top : 0,
               br_wr, has ? callee->rt : NULL);
    for (int i = 0; i < na; i++) args[i].v.i32 = a[i];
}

/* Where the bridge lies: the top 16 KB of the module's declared memory,
 * and, below that, the string area past its last string (the strings
 * are packed from the area's start, 8 KB, most modules use under 1 KB):
 * strings and bridge are then one run of memory, held 4 KB at a time
 * as it is used (nb_interp.c: the high piece). A module too small for
 * it (under 20 KB) gets no bridge: extern_tramp checks bridge_top. */
static void bridge_place(app_t* a, size_t mem_size) {
    if (mem_size >= 16384 + 4096) {
        uint32_t top = (uint32_t)mem_size, base = top - 16384;
        size_t de = nb_runtime_data_end(a->rt);
        if (top >= 24576 && de > top - 24576 && de <= base) base = (uint32_t)((de + 15) & ~(size_t)15);
        a->bridge_base = base;
        a->bridge_top  = top;
    } else {
        a->bridge_base = a->bridge_top = 0;
    }
    a->bridge_hwm = a->bridge_base;
}

/* One string argument (args[0]) copied into the callee's memory on the
 * callee's core. */
typedef struct { const char* target; const char* str; } one_str;
static void one_str_prep(void* user, wasm_val* args, int n_args) {
    one_str* o = (one_str*)user;
    uint32_t addr = 0;
    if (n_args > 0 && shell_host_bridge_str(o->target, (const uint8_t*)o->str,
                                            (uint32_t)strlen(o->str) + 1, &addr) == 0)
        args[0].v.i32 = (int32_t)addr;
}


static int extern_tramp(void* user, int32_t* stk, int* sp) {
    extern_ctx* ec = (extern_ctx*)user;
    /* Lazy binding: look the provider up on first use, so modules can be
     * loaded in any order and providers can arrive later; and again when
     * modules have come or gone since. */
    if (ec->self && ec->mod && ec->gen != kernel_generation(ec->sh->k)) {   /* lazily bound ones only (host bindings name fixed modules) */
        kernel_lock();
        free((void*)ec->mod);
        ec->mod = NULL;
        kernel_unlock();
    }
    if (!ec->mod) {
        kernel_lock();
        if (!ec->mod) {
            const char* owner = resolve_owner(ec->sh, ec);
            if (!owner) {
                fprintf(stderr, "shell: %s calls '%s' but no module provides it\n",
                        ec->self ? ec->self : "?", ec->fn);
                kernel_unlock();
                return K_ERR_NO_SUCH_FN;
            }
            ec->mod = strdup(owner);
            ec->gen = kernel_generation(ec->sh->k);
        }
        kernel_unlock();
        if (!ec->mod) return K_ERR_OOM;
    }
    /* Capacity: 16 params covers all current call sites (the widest is
     * register_app_name's 9 params). Bump if a future call needs more. */
    wasm_val args[16] = {0};
    if (ec->n_params > 16) return -1; /* should never happen */
    for (int i = 0; i < ec->n_params; i++) {
        args[i].t = WT_I32;
        args[i].v.i32 = stk[*sp - ec->n_params + i];
    }
    *sp -= ec->n_params;

    /* Buffer-bridge: arguments the extern line declares `str`, `buf` or
     * `out` point into the caller's memory. When the callee is another
     * module, what they point at is copied into the callee's bridge
     * region (or, for `out`, room is made there and copied back after
     * the call) and the argument rewritten, or the callee would read and
     * write its own memory. */
    bridge_job* job = NULL;
    int refuse_call = 0;
    nb_runtime* caller_rt = g_primary_rt;
    if (ec->str_mask | ec->buf_mask | ec->out_mask) {
        kernel_lock();
        app_t* callee = find_app_by_name(ec->sh, ec->mod);
        int other = callee && callee->rt != caller_rt && caller_rt;
        kernel_unlock();
        int refuse = 0;
        if (other && (job = malloc(sizeof *job)) == NULL) refuse = 1;
        if (other && job) {
            job->sh = ec->sh;
            job->callee = ec->mod;
            int32_t a[32]; int cut = 0;
            int na = ec->n_params < 32 ? ec->n_params : 32;
            for (int i = 0; i < na; i++) a[i] = args[i].v.i32;
            refuse = bridge_collect(&job->c, a, na, ec->str_mask, ec->buf_mask, ec->out_mask,
                                    br_rd, caller_rt, &cut) != 0;
            for (int i = 0; i < na; i++) args[i].v.i32 = a[i];
            if (refuse) { free(job); job = NULL; }
            if (cut && !refuse && !ec->cut_said) {
                ec->cut_said = 1;
                printf("[bridge] %s -> %s.%s: text over %d bytes cut to %d (a module "
                       "call copies at most %d a buffer: send it in pieces)\n",
                       ec->self ? ec->self : "?", ec->mod, ec->fn, BRIDGE_MAX,
                       BRIDGE_MAX, BRIDGE_MAX);
            }
        }
        refuse_call = refuse;
    }

    if (refuse_call) {
        if (!ec->bad_said) {
            ec->bad_said = 1;
            printf("[bridge] %s -> %s.%s: refused: a text or buffer argument that is not "
                   "the caller's memory, or more than %d of them\n",
                   ec->self ? ec->self : "?", ec->mod ? ec->mod : "?", ec->fn, BRIDGE_BUFS);
        }
        if (ec->returns) stk[(*sp)++] = -1;
        return 0;
    }
    wasm_val ret;
    int rc = kernel_call_prep(ec->sh->k, ec->mod, ec->fn, args,
                              ec->n_params, ec->returns ? &ret : NULL,
                              job ? bridge_prep : NULL, job);
    if (job && rc == K_OK) bridge_give(&job->c, br_wr, caller_rt);
    free(job);
    if (rc == K_ERR_NO_SUCH_FN && ec->self) {
        /* Provider was unloaded; forget it so the next call re-resolves. */
        free((void*)ec->mod);
        ec->mod = NULL;
    }
    /* Refused by the caller's clamp: the call fails (-1), the caller
     * goes on. */
    if (rc == K_ERR_REFUSED) {
        if (ec->returns) stk[(*sp)++] = -1;
        return 0;
    }
    if (rc != K_OK) return rc;
    if (ec->returns) stk[(*sp)++] = ret.v.i32;
    return 0;
}

/* Build the host-binding table. Each entry is (name, n_params, returns,
 * fn, user_data). We know the shape of every driver's externs from the
 * kernel registration. */
static int build_host_bindings(shell_t* sh) {
    struct { const char* mod; const char* fn; int np; int ret; } externs[] = {
        /* host_log */
        { "host_log", "host_print",           1, 0 },
        { "host_log", "host_printnum",        1, 0 },
        { "host_log", "host_print_str",       1, 0 },
        /* host_mem (used by translate, ml, network modules) */
        { "host_mem", "host_mem_request",     1, 1 },
        { "host_mem", "host_mem_reset",       0, 0 },
        /* host_draw (21 fns) */
        { "host_draw", "host_draw_clear",         3, 0 },
        { "host_draw", "host_draw_fill",          3, 0 },
        { "host_draw", "host_draw_alpha",         1, 0 },
        { "host_draw", "host_draw_hsl",           3, 0 },
        { "host_draw", "host_draw_stroke_color",  3, 0 },
        { "host_draw", "host_draw_stroke",        1, 0 },
        { "host_draw", "host_draw_rect",          4, 0 },
        { "host_draw", "host_draw_rect_stroke",   4, 0 },
        { "host_draw", "host_draw_rrect",         5, 0 },
        { "host_draw", "host_draw_circle",        3, 0 },
        { "host_draw", "host_draw_circle_stroke", 3, 0 },
        { "host_draw", "host_draw_line",          4, 0 },
        { "host_draw", "host_draw_tri",           6, 0 },
        { "host_draw", "host_draw_pixel",         2, 0 },
        { "host_draw", "host_draw_text",          4, 0 },
        { "host_draw", "host_draw_textnum",       3, 0 },
        { "host_draw", "host_draw_str",           3, 0 },
        { "host_draw", "host_draw_font",          1, 0 },
        { "host_draw", "host_draw_camera",        2, 0 },
        { "host_draw", "host_draw_width",         0, 1 },
        { "host_draw", "host_draw_height",        0, 1 },
        /* what Opcode programs call too (tests/test_opcode.c HOSTS) */
        { "host_draw", "host_draw_poly",          5, 0 },
        { "host_draw", "host_draw_pixels",        6, 0 },
        { "host_draw", "host_draw_rects",         2, 0 },
        /* host_audio */
        { "host_audio", "host_audio_beep",        2, 0 },
        { "host_audio", "host_audio_tone",        3, 0 },
        { "host_audio", "host_audio_stop",        0, 0 },
        /* host_persist */
        { "host_persist", "host_persist_save",    2, 0 },
        { "host_persist", "host_persist_load",    1, 1 },
        { "host_persist", "host_persist_list",    0, 1 },
        { "host_persist", "host_persist_delete",  1, 0 },
        /* host_persist observability — for the memdump UI module. */
        { "host_persist", "host_persist_count_entries", 0, 1 },
        { "host_persist", "host_persist_get_key",       3, 1 },
        { "host_persist", "host_persist_get_size",      1, 1 },
        /* host_persist activity ring — recent save/load/delete events. */
        { "host_persist", "host_persist_event_count",   0, 1 },
        { "host_persist", "host_persist_event_op",      1, 1 },
        { "host_persist", "host_persist_event_key",     3, 1 },
        { "host_persist", "host_persist_event_age_ms",  1, 1 },
        /* host_clipboard */
        { "host_clip", "host_clip_write",         2, 0 },
        { "host_clip", "host_clip_read",          2, 1 },
        { "host_clip", "host_clip_len",           0, 1 },
        { "host_clip", "host_clip_clear",         0, 0 },
        /* host_time — kernel-owned millisecond clock */
        { "host_time", "host_time_ms",            0, 1 },
        { "host_time", "host_input_stat",         1, 1 },
        { "host_time", "host_key_held",           1, 1 },
        { "host_time", "host_screen_stat",        1, 1 },
        { "host_time", "host_pointer",            1, 1 },
        { "host_time", "host_pointer_event",      0, 1 },
        /* host_sys — power, unloading, attached devices */
        { "host_sys", "host_power",               1, 1 },
        { "host_sys", "host_mod_unload",          1, 1 },
        { "host_sys", "host_mod_domain",          2, 1 },
        { "host_sys", "host_mod_trust",           1, 1 },
        { "host_sys", "host_domain_new",          0, 1 },
        { "host_sys", "host_mod_domain_of",       1, 1 },
        { "host_sys", "host_fn_share",            2, 1 },
        { "host_sys", "host_usb_device",          3, 1 },
        { "host_sys", "host_card_stat",           1, 1 },
        { "host_sys", "host_serial_raw",          1, 1 },
        { "host_sys", "host_net_up",              1, 1 },
        { "host_sys", "host_net_input",           2, 1 },
        { "host_sys", "host_net_output",          2, 1 },
        { "host_sys", "host_net_poll",            0, 1 },
        { "host_sys", "host_net_ip",              1, 1 },
        { "host_sys", "host_tcp_open",            2, 1 },
        { "host_sys", "host_tcp_state",           1, 1 },
        { "host_sys", "host_tcp_write",           3, 1 },
        { "host_sys", "host_tcp_read",            3, 1 },
        { "host_sys", "host_tcp_close",           1, 1 },
        { "host_sys", "host_tls_open",            2, 1 },
        { "host_sys", "host_tls_state",           1, 1 },
        { "host_sys", "host_tls_error",           1, 1 },
        { "host_sys", "host_tls_write",           3, 1 },
        { "host_sys", "host_tls_read",            3, 1 },
        { "host_sys", "host_tls_close",           1, 1 },
        { "host_sys", "host_serial_write",        2, 1 },
        { "host_sys", "host_serial_read",         2, 1 },
        { "host_sys", "host_mmio_read",           1, 1 },
        { "host_sys", "host_mmio_write",          2, 0 },
        { "host_sys", "host_fw_prop",             3, 1 },
        { "host_sys", "host_card_test",           2, 1 },
        { "host_sys", "host_mod_delete",          1, 1 },
        { "host_sys", "host_data_size",           2, 1 },
        { "host_sys", "host_data_read_at",        5, 1 },
        /* host_kreg — kernel-registry introspection */
        { "host_kreg", "host_kmod_count",         0, 1 },
        { "host_kreg", "host_kmod_name",          3, 1 },
        { "host_kreg", "host_kfn_count",          1, 1 },
        { "host_kreg", "host_kfn_name",           4, 1 },
        { "host_kreg", "host_kfn_params",         2, 1 },
        /* host_cortex — plans, name hashes, weights (host_plan.c) */
        { "host_cortex", "host_plan_run",         2, 1 },
        { "host_cortex", "host_plan_result",      0, 1 },
        { "host_cortex", "host_plan_step",        2, 1 },
        { "host_cortex", "host_hash_name",        1, 1 },
        { "host_cortex", "host_module_count",     0, 1 },
        { "host_cortex", "host_weight_set",       3, 0 },
        { "host_cortex", "host_weight_get",       2, 1 },
        /* host_genesis — load modules from genesis pool */
        { "host_genesis", "host_load_genesis",    1, 1 },
        /* host_dispatch — calls by the function's name only. The
         * terminal, the repl and the IDE use it for a line the user
         * typed (`call FN ARGS`). */
        { "host_dispatch", "host_call",           4, 1 },
        { "host_dispatch", "host_post",           3, 1 },
        { "host_dispatch", "host_call_ok",        0, 1 },
        { "host_dispatch", "host_providers",      1, 1 },
    };
    int n = (int)(sizeof(externs) / sizeof(externs[0]));
    sh->host_bindings = calloc(n, sizeof(nb_host_binding));
    if (!sh->host_bindings) return -1;
    for (int i = 0; i < n; i++) {
        extern_ctx* ec = calloc(1, sizeof(extern_ctx));
        if (!ec) return -1;
        ec->sh = sh;
        ec->mod = externs[i].mod;
        ec->fn = externs[i].fn;
        ec->n_params = externs[i].np;
        ec->returns = externs[i].ret;
        sh->host_bindings[i].name = (char*)externs[i].fn;
        sh->host_bindings[i].n_params = externs[i].np;
        sh->host_bindings[i].returns = externs[i].ret;
        sh->host_bindings[i].fn = extern_tramp;
        sh->host_bindings[i].user = ec;
    }
    sh->n_host_bindings = n;
    return 0;
}

static void free_host_bindings(shell_t* sh) {
    if (!sh->host_bindings) return;
    for (int i = 0; i < sh->n_host_bindings; i++) {
        free(sh->host_bindings[i].user);
    }
    free(sh->host_bindings);
    sh->host_bindings = NULL;
    sh->n_host_bindings = 0;
}

/* ─── App-level wasm invoker ──────────────────────────────────────── */

/* The kernel has exactly one invoker callback. We need to dispatch to
 * the right app's runtime. Approach: every time we register a function
 * with the kernel, we also record (instance, wasm_index) → fn_name in
 * the owning app. The invoker uses the `instance` pointer (which is
 * the nb_runtime*) to find the app, then looks up the name. */

static app_t* find_app_by_runtime(shell_t* sh, nb_runtime* rt) {
    for (int i = 0; i < sh->n_apps; i++) {
        if ((*sh->apps[i]).rt == rt) return (sh->apps[i]);
    }
    return NULL;
}

static app_t* find_app_by_name(shell_t* sh, const char* name) {
    if (!name) return NULL;
    for (int i = 0; i < sh->n_apps; i++) {
        if ((*sh->apps[i]).name && !strcmp((*sh->apps[i]).name, name)) {
            return (sh->apps[i]);
        }
    }
    return NULL;
}

static int shell_wasm_invoker(void* ctx, void* instance, uint32_t fn_index,
                              const wasm_val* args, int n_args,
                              wasm_val* result) {
    shell_t* sh = (shell_t*)ctx;
    /* The app table may grow (and move) when another core loads a
     * module: look the function up under the kernel lock. */
    kernel_lock();
    app_t* a = find_app_by_runtime(sh, (nb_runtime*)instance);
    const char* name = NULL;
    if (a && fn_index < (uint32_t)a->n_fn_names) name = a->fn_names[fn_index];
    kernel_unlock();
    if (!a) return K_ERR_NO_SUCH_MODULE;
    if (!name) return K_ERR_NO_SUCH_FN;
    if (a->parked && app_wake(sh, a) != 0) return K_ERR_NO_SUCH_MODULE;
    a->depth++;
    a->last_use = ++g_use_tick;
    a->last_ms = host_time_now_ms();

    int32_t int_args[16];
    for (int i = 0; i < n_args && i < 16; i++) int_args[i] = args[i].v.i32;
    int32_t out = 0; int returns = 0; int trapped = 0;
    char trap[160] = {0};
    /* Switch primary_rt to the callee's runtime so memory-bridged host
     * primitives (host_draw_str, host_mem_request, ...) read/write the
     * correct module's linear memory. Restore on exit so an outer caller
     * sees its own rt again. This is what makes apps invokable from
     * within other apps' tick functions (e.g. desktop_tick -> clock_tick). */
    nb_runtime* prev_rt = g_primary_rt;
    g_primary_rt = (nb_runtime*)instance;
    /* A held init (a module not the system's, see shell_init_modules):
     * run it once, before the first other call into the module. */
    kernel_lock();
    char held[64] = {0};
    a = find_app_by_runtime(sh, (nb_runtime*)instance);
    if (a && a->init_held && a->init_fn && strcmp(name, a->init_fn) != 0) {
        snprintf(held, sizeof held, "%s", a->init_fn);
        a->init_held = 0;
    } else if (a && a->init_held && a->init_fn && !strcmp(name, a->init_fn)) {
        a->init_held = 0;                     /* its init called directly: that is the run */
    }
    kernel_unlock();
    if (held[0]) {
        int32_t io = 0; int ir = 0, it = 0; char itrap[160] = {0};
        nb_runtime_invoke((nb_runtime*)instance, held, NULL, 0, &io, &ir, &it, itrap, sizeof itrap);
        if (it) fprintf(stderr, "shell: init %s trapped: %s\n", held, itrap);
    }
    nb_runtime_invoke((nb_runtime*)instance, name, int_args, n_args,
                      &out, &returns, &trapped, trap, sizeof(trap));
    g_primary_rt = prev_rt;
    kernel_lock();
    a = find_app_by_runtime(sh, (nb_runtime*)instance);
    if (a && a->depth > 0) a->depth--;
    /* no call into it under way: what was bridged in belonged to calls
     * that ended, so the bridge starts again at its base (it holds what
     * one call passes, not 16 KB over time) */
    if (a && a->depth == 0) a->bridge_hwm = a->bridge_base;
    kernel_unlock();
    if (trapped) {
        /* `a` may have moved if the call loaded modules; look it up again. */
        kernel_lock();
        a = find_app_by_runtime(sh, (nb_runtime*)instance);
        fprintf(stderr, "shell: trap in %s: %s\n",
                a && a->name ? a->name : "?", trap);
        kernel_unlock();
        return K_ERR_TRAP;
    }
    if (returns && result) { result->t = WT_I32; result->v.i32 = out; }
    return K_OK;
}

/* Append a function name to an app's index table. Returns the newly
 * assigned wasm_index. */
static int app_append_fn(app_t* a, const char* name) {
    if (a->n_fn_names >= a->cap_fn_names) {
        int nc = a->cap_fn_names ? a->cap_fn_names * 2 : 16;
        char** nn = realloc(a->fn_names, nc * sizeof(char*));
        if (!nn) return -1;
        a->fn_names = nn;
        a->cap_fn_names = nc;
    }
    char* dup = strdup(name);
    if (!dup) return -1;
    a->fn_names[a->n_fn_names] = dup;
    return a->n_fn_names++;
}

/* ─── Map NB function signature → kernel registration ────────────── */

/* The NB AST tells us each exported function's parameter count and
 * whether it returns a value. NB only has i32/f32 and for the current
 * runtime everything is i32, so we use WT_I32 uniformly. */

static int register_app_function(shell_t* sh, app_t* a,
                                  const char* fn_name,
                                  int n_params, int returns) {
    int idx = app_append_fn(a, fn_name);
    if (idx < 0) return -1;
    wasm_type params[16];
    for (int i = 0; i < n_params && i < 16; i++) params[i] = WT_I32;
    wasm_type ret = returns ? WT_I32 : WT_VOID;
    int rc = kernel_register_function(sh->k, a->name, fn_name,
                                      n_params > 0 ? params : NULL,
                                      n_params, ret, NULL,
                                      (uint32_t)idx, NULL);
    return rc;
}

/* ─── Load an NB module and plug it in ───────────────────────────── */

#define APP_BLOCK 16
static app_t* alloc_app_slot(shell_t* sh) {
    for (int i = 0; i < sh->n_apps; i++)
        if (!(*sh->apps[i]).name && !(*sh->apps[i]).rt) return sh->apps[i];
    if (sh->n_apps >= sh->cap_apps) {
        int nc = sh->cap_apps ? sh->cap_apps * 2 : 8;
        app_t** na = realloc(sh->apps, nc * sizeof(app_t*));
        if (!na) return NULL;
        memset(na + sh->cap_apps, 0, (nc - sh->cap_apps) * sizeof(app_t*));
        sh->apps = na;
        sh->cap_apps = nc;
    }
    /* entries come 16 to a block (about 180 KB): one each was under the
     * watch's 16 KB line and filled its internal RAM */
    if (sh->pool_left == 0) {
        app_t* blk = calloc(APP_BLOCK, sizeof(app_t));
        app_t** nb = blk ? realloc(sh->pools, (sh->n_pools + 1) * sizeof(app_t*)) : NULL;
        if (!nb) { free(blk); return NULL; }
        sh->pools = nb;
        sh->pools[sh->n_pools++] = blk;
        sh->pool_left = APP_BLOCK;
    }
    app_t* a = &sh->pools[sh->n_pools - 1][APP_BLOCK - sh->pool_left--];
    sh->apps[sh->n_apps++] = a;
    return a;
}

static int header_value(const char* src, const char* key, char* out, size_t max);

/* Compile the module's functions to native code (nb/nb_native.c), unless
 * its header or footer says `native: 0`. Says on the serial port what
 * happened. A function the compiler leaves out stays interpreted. */
static void native_compile(shell_t* sh, app_t* a, const char* src) {
    char v[16];
    const char* fv = cas10_get(a, "native");
    int quiet = sh->cfg.log_sink == 2;
    if ((header_value(src, "native", v, sizeof v) && atoi(v) == 0) ||
        (fv && atoi(fv) == 0)) {
        if (!quiet) fprintf(stderr, "[native] %s: interpreted (native: 0)\n", a->name);
        return;
    }
    nb_native_info info;
    int n = nb_runtime_compile_native(a->rt, &info);
    if (quiet || g_waking) return;
    unsigned kb = (unsigned)((info.code_bytes + 1023) / 1024);
    if (n < 0)
        fprintf(stderr, "[native] %s: interpreted (%s)\n", a->name, info.reason);
    else if (n == info.n_funcs)
        fprintf(stderr, "[native] %s: %d functions, %u KB\n", a->name, n, kb);
    else
        fprintf(stderr, "[native] %s: %d of %d functions, %u KB (interpreted: %s)\n",
                a->name, n, info.n_funcs, kb, info.reason);
}

/* ─── Load on demand: parking ─────────────────────────────────────
 * A parked module keeps its name, text, footer, data blocks, its
 * functions in the kernel's table and its runtime object (the kernel's
 * handle for it); its program, memory pages, native code, parsed text
 * and bytecode are freed. The first call into it, or a string bridged
 * into it, builds it again from its text into the same runtime object
 * (app_wake), and its init runs before that call. Only a module that
 * says `park: 1` in its footer is parked: its state lives in its footer
 * and blocks, not in its memory. */
/* THE TEXT STAYS ON THE CARD (ramload's next step, 2026-12-03: the text
 * of every parked module was held in RAM, 1.4 MB for the watch's 53, and
 * a full card's 190 did not fit). A parked module that has its file on
 * the card, saved, keeps only its header (the comment lines before the
 * code: host_cas9_get and the shell read it); its footer and data blocks
 * are held apart as before. Waking, saving and host_mod_text read the
 * code back from the file (app_src_full). Only where the port parks
 * (cfg.park: the watch; the Pi in disk mode). */
static size_t header_length(const char* src) {
    const char* p = src;
    while (*p) {
        const char* eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        const char* q = p;
        while (*q == ' ' || *q == '\t') q++;
        if (len && !(q[0] == '/' && q[1] == '/') && q < p + len) break;
        if (!eol) return strlen(src);
        p = eol + 1;
    }
    return (size_t)(p - src);
}
static void app_src_cut(shell_t* sh, app_t* a) {
    if (!sh->cfg.park || !sh->card || !a->src || a->src_cut ||
        !a->parked || a->temp || a->src_dirty || !a->fname[0]) return;
    size_t h = header_length(a->src);
    if (h + 256 >= strlen(a->src)) return;      /* not worth it */
    char* hd = malloc(h + 1);
    if (!hd) return;
    memcpy(hd, a->src, h);
    hd[h] = 0;
    free(a->src);
    a->src = hd;
    a->src_cut = 1;
    /* the blocks held in RAM go too (their names, sizes and the lazy
     * ones' places stay): read back from the file when asked for */
    int any = 0;
    for (int b = 0; b < a->n_blk; b++) if (a->blk[b].dirty || a->blk[b].name[0] == '~') any = -1;
    if (any == 0)
        for (int b = 0; b < a->n_blk; b++)
            if (!a->blk[b].lazy && a->blk[b].text) { free(a->blk[b].text); a->blk[b].text = NULL; any = 1; }
    if (any == 1) a->blk_cut = 1;
}
static app_t* parse_module_file(const char* text);
static void free_module_file(app_t* a);
static char* card_read_lean(fat_fs* fs, const char* dir, const char* fname,
                            uint32_t size, uint32_t* out_len);
static void app_blocks_back(app_t* a) {
    a->blk_cut = 0;
    if (!g_fat || !a->fname[0]) return;
    uint32_t size = 0, got = 0;
    char probe[1];
    if (fat_read_at(g_fat, app_dir(a), a->fname, 0, (uint8_t*)probe, 0, &got, &size) != 0) return;
    char* t = card_read_lean(g_fat, app_dir(a), a->fname, size, NULL);
    if (t) {
        app_t* f = parse_module_file(t);
        for (int b = 0; f && b < a->n_blk; b++) {
            if (a->blk[b].lazy || a->blk[b].text) continue;
            for (int c = 0; c < f->n_blk; c++)
                if (!strcmp(f->blk[c].name, a->blk[b].name)) {
                    if (f->blk[c].lazy) {
                        /* large in the file: read from there */
                        a->blk[b].lazy = 1;
                        a->blk[b].foff = f->blk[c].foff;
                        a->blk[b].fspan = f->blk[c].fspan;
                        a->blk[b].lw = f->blk[c].lw;
                        a->blk[b].last = f->blk[c].last;
                        a->blk[b].lines = f->blk[c].lines;
                    }
                    a->blk[b].text = f->blk[c].text;
                    a->blk[b].len = f->blk[c].len;
                    f->blk[c].text = NULL;
                    break;
                }
        }
        free_module_file(f);
    }
    free(t);
}
static int app_src_full(shell_t* sh, app_t* a) {
    if (a->blk_cut) app_blocks_back(a);
    if (!a->src_cut) return 0;
    if (!sh->card) return -1;
    uint32_t size = 0, got = 0;
    char probe[1];
    if (fat_read_at(sh->card, app_dir(a), a->fname, 0, (uint8_t*)probe, 0, &got, &size) != 0) return -1;
    char* t = card_read_lean(sh->card, app_dir(a), a->fname, size, NULL);
    if (!t) return -1;
    size_t cl = code_length(t);
    t[cl] = 0;
    char* shrunk = realloc(t, cl + 1);
    free(a->src);
    a->src = shrunk ? shrunk : t;
    a->src_cut = 0;
    return 0;
}

static int app_parkable(shell_t* sh, app_t* a) {
    if (!sh->cfg.park || !a->rt || a->parked || a->temp || a->depth > 0) return 0;
    const char* p = cas10_get(a, "park");
    if (!p || atoi(p) != 1) return 0;
    char v[16];
    if (a->src && header_value(a->src, "unload", v, sizeof v) && !strncmp(v, "no", 2)) return 0;
    return 1;
}

/* Parked when loaded, though it does not say park: 1 (2026-12-03: a
 * full card on the watch ran out of memory loading modules nobody used):
 * a module that is not open, not a service and has no boot-time init
 * only waits until it is first called; nothing of it ran yet, so nothing
 * is lost. Once woken its memory stays (its state may live there: never
 * parked again, unlike park: 1). An app nobody opens, a library no app
 * uses holds only its header. */
static int app_lazy_at_load(shell_t* sh, app_t* a) {
    if (!sh->cfg.park || !a->rt || a->parked || a->temp || !a->src) return 0;
    const char* o = cas10_get(a, "open");
    if (o && atoi(o) != 0) return 0;
    char v[24];
    if (header_value(a->src, "unload", v, sizeof v) && !strncmp(v, "no", 2)) return 0;
    /* a service stays: the desktop's first paint calls most of them, and
     * one woken then needs its memory after the card has filled it */
    if (!header_value(a->src, "category", v, sizeof v)) return 0;
    if (!strcmp(v, "service")) return 0;
    /* an init runs when it wakes, before the call; only the system's
     * own parts (system tools, devices, input) may need theirs at boot
     * (a background job, a saved network) */
    if (a->init_fn && (!strcmp(v, "system") || !strcmp(v, "device") || !strcmp(v, "input")))
        return 0;
    return 1;
}

/* Will a module of this text wait, unbuilt, for its first call
 * (app_lazy_at_load), as far as its text says? Not open, not a
 * service, not unload: no, not a part of the system that may run at
 * boot. Asked before it is read in, for the room check. */
static int text_lazy(const char* text) {
    char v[24];
    if (header_value(text, "unload", v, sizeof v) && !strncmp(v, "no", 2)) return 0;
    if (!header_value(text, "category", v, sizeof v)) return 0;
    if (!strcmp(v, "service") || !strcmp(v, "system") || !strcmp(v, "device") ||
        !strcmp(v, "input")) return 0;
    const char* mark = NULL;
    for (const char* q = text; (q = strstr(q, "// cas10:")) != NULL; q += 9) mark = q;
    const char* o = mark ? strstr(mark, "\n// open:") : NULL;
    if (o) {
        o += 9;
        while (*o == ' ') o++;
        if (atoi(o) != 0) return 0;
    }
    return 1;
}

static void app_park(shell_t* sh, app_t* a) {
#ifdef NEOS_MEM_TRACE
    mt_note_park(a);
#endif
    nb_runtime_park(a->rt);
    if (a->bc) { nb_bytecode_free(a->bc); a->bc = NULL; }
    if (a->mod) { nb_free(a->mod); a->mod = NULL; }
    a->parked = 1;
    app_src_cut(sh, a);
    if (sh->cfg.log_sink != 2) fprintf(stderr, "[park] %s\n", a->name);
}

/* Every idle parkable module but keep goes back (memory is short):
 * how many were parked. */
static int park_all_idle(shell_t* sh, app_t* keep) {
    int n = 0;
    for (int i = 0; i < sh->n_apps; i++) {
        app_t* o = (sh->apps[i]);
        if (o == keep || !o->name || !app_parkable(sh, o)) continue;
        app_park(sh, o);
        n++;
    }
    return n;
}

/* The module's calls to other modules: an extern_ctx for each extern it
 * declares that no host binding covers, then for each function it calls
 * that it does not define and that another module provides (any module's
 * function can be called without declaring it). Kept in a->extern_ctxs;
 * built at load, or at the first wake of a module loaded lazily.
 * 0, or -1 out of memory (what was made stays in a->extern_ctxs). */
static int app_ctx_add(app_t* a, extern_ctx* ec) {
    void** nev = realloc(a->extern_ctxs, (size_t)(a->n_extern_ctxs + 1) * sizeof(void*));
    if (!nev) return -1;
    a->extern_ctxs = nev;
    a->extern_ctxs[a->n_extern_ctxs++] = ec;
    return 0;
}
static int app_name_bound(shell_t* sh, app_t* a, const char* name) {
    for (int j = 0; j < sh->n_host_bindings; j++)
        if (!strcmp(sh->host_bindings[j].name, name)) return 1;
    for (int j = 0; j < a->n_extern_ctxs; j++) {
        extern_ctx* ec = (extern_ctx*)a->extern_ctxs[j];
        if (ec && !strcmp(ec->fn, name)) return 1;
    }
    return 0;
}
static int app_make_externs(shell_t* sh, app_t* a, nb_module* mod, nb_bytecode* bc) {
    int n_ex = nb_module_extern_count(mod);
    for (int i = 0; i < n_ex; i++) {
        const nb_extern* ex = nb_module_extern(mod, i);
        if (!ex || app_name_bound(sh, a, ex->name)) continue;
        extern_ctx* ec = calloc(1, sizeof(extern_ctx));
        if (!ec) return -1;
        ec->sh = sh;
        ec->mod = NULL;                 /* resolved on first call */
        ec->fn  = strdup(ex->name);
        ec->n_params = ex->n_params;
        ec->returns = (ex->ret != NB_T_NONE);
        ec->self = a->name;
        ec->str_mask = ex->str_mask;
        ec->buf_mask = ex->buf_mask;
        ec->out_mask = ex->out_mask;
        if (!ec->fn || app_ctx_add(a, ec) != 0) { free((void*)ec->fn); free(ec); return -1; }
    }
    int nfn = nb_bytecode_func_count(bc);
    for (int fi = 0; fi < nfn; fi++) {
        const nb_emitted_func* ef = nb_bytecode_func(bc, fi);
        for (int ci = 0; ef && ci < ef->n_call_sites; ci++) {
            const char* target = ef->call_targets[ci];
            if (!target || !target[0] || nb_bytecode_find(bc, target)) continue;
            if (app_name_bound(sh, a, target)) continue;
            int np = 0, ret = 0;
            if (!find_signature(sh, target, &np, &ret)) continue;   /* link reports it */
            extern_ctx* ec = calloc(1, sizeof(extern_ctx));
            if (!ec) return -1;
            ec->sh = sh;
            ec->fn = strdup(target);
            ec->n_params = np;
            ec->returns = ret;
            ec->self = a->name;
            if (!ec->fn || app_ctx_add(a, ec) != 0) { free((void*)ec->fn); free(ec); return -1; }
        }
    }
    return 0;
}
/* The bindings a program is linked with: the shared host bindings, then
 * the module's extern_ctxs. malloc'd (the caller frees), NULL no memory. */
static nb_host_binding* app_bindings(shell_t* sh, app_t* a, int* n_out) {
    int nb = sh->n_host_bindings + a->n_extern_ctxs;
    nb_host_binding* b = calloc(nb > 0 ? nb : 1, sizeof *b);
    if (!b) return NULL;
    memcpy(b, sh->host_bindings, sh->n_host_bindings * sizeof *b);
    int n = sh->n_host_bindings;
    for (int i = 0; i < a->n_extern_ctxs; i++) {
        extern_ctx* ec = (extern_ctx*)a->extern_ctxs[i];
        if (!ec) continue;
        b[n].name = (char*)ec->fn;
        b[n].n_params = ec->n_params;
        b[n].returns = ec->returns;
        b[n].fn = extern_tramp;
        b[n].user = ec;
        n++;
    }
    *n_out = n;
    return b;
}

static int app_wake_try(shell_t* sh, app_t* a, int last_try);
static int app_lazy_check(shell_t* sh, app_t* a, nb_module* mod);
static int app_back_from_aside(shell_t* sh, app_t* a);

static int app_wake(shell_t* sh, app_t* a) {
    if (!a || !a->parked) return 0;
    if (!a->src) return -1;
    if (a->src_cut && app_src_full(sh, a) != 0) {
        fprintf(stderr, "[wake] %s: its file could not be read again\n", a->name);
        return -1;
    }
    /* short of memory (the module could not be built, or not with the
     * pages its header asks): the other idle parked-kind modules go back
     * and it is tried once more (load on demand by memory, not only by
     * count) */
    int rc = app_wake_try(sh, a, 0);
    if (rc == 1) {
        int n = park_all_idle(sh, a);
        rc = app_wake_try(sh, a, 1);
        if (sh->cfg.log_sink != 2)
            fprintf(stderr, "[wake] %s: memory short, %d others parked first%s\n",
                    a->name, n, rc == 0 ? "" : "; still no room");
    }
    return rc == 0 ? 0 : -1;
}

/* 0 woken, 1 short of memory (nothing changed; on the last try: woken
 * with less memory than asked, or -1), -1 could not be built. */
static int app_wake_try(shell_t* sh, app_t* a, int last_try) {
    /* room first: at most park_awake parkable modules awake at once; the
     * least recently used idle one goes back */
    if (sh->cfg.park_awake > 0) {
        for (;;) {
            int awake = 0;
            app_t* lru = NULL;
            for (int i = 0; i < sh->n_apps; i++) {
                app_t* o = (sh->apps[i]);
                if (o == a || !o->name || !app_parkable(sh, o)) continue;
                awake++;
                if (!lru || o->last_use < lru->last_use) lru = o;
            }
            if (awake < sh->cfg.park_awake || !lru) break;
            app_park(sh, lru);
        }
    }
    /* (A block of the whole declared memory was set aside here while
     * the program was built, so its pieces could not split it. Memory is
     * now held 4 KB at a time as it is used, 2026-12-03: nothing to set
     * aside.) */
    if (a->lazy == 2) return -1;              /* refused by the checker at its first wake */
    nb_module* mod = nb_parse(a->src, a->name);
    /* loaded lazily: the checker runs now, before any of it runs, as it
     * would have at boot; then its calls to other modules are bound */
    if (a->lazy && mod && nb_module_error_count(mod) == 0 && app_lazy_check(sh, a, mod) != 0) {
        nb_free(mod);
        a->lazy = 2;
        return -1;
    }
    nb_bytecode* bc = mod && nb_module_error_count(mod) == 0 ? nb_emit_bytecode(mod, 1) : NULL;
    if (bc && a->lazy) {
        if (app_make_externs(sh, a, mod, bc) != 0) { nb_bytecode_free(bc); bc = NULL; }
        else a->lazy = 0;
    }
    int n = 0;
    nb_host_binding* bindings = bc ? app_bindings(sh, a, &n) : NULL;
    nb_runtime* fresh = NULL;
    if (bindings) {
        nb_rt_backend actual;
        fresh = nb_runtime_load(NB_RT_BACKEND_INTERP, bc, bindings, n, &actual);
        free(bindings);
    }
    /* the parsed text and the bytecode go before the memory is grown:
     * the program is built (they were the peak; the compiler's 132 KB
     * of text did not fit beside its 8 pages on the watch) */
    const nb_meta* meta = mod ? nb_module_meta(mod) : NULL;
    int want_pages = meta ? meta->memory : 0;
    int built = bc != NULL;
    if (bc) nb_bytecode_free(bc);
    if (mod) nb_free(mod);
    if (!fresh) {
        if (!last_try && built) return 1;
        fprintf(stderr, "[wake] %s: could not be built again\n", a->name);
        return -1;
    }
    if (a->foreign) {
        static nb_mem_pool foreign_pool_w = { 0, 1024 };
        nb_runtime_set_mem_limits(fresh, 256, &foreign_pool_w);
    }
    if (want_pages > 0) nb_runtime_set_initial_pages(fresh, want_pages);
    char bv[24];
    if (!a->foreign && header_value(a->src, "budget", bv, sizeof bv))
        nb_runtime_set_budget(fresh, atoi(bv));
    nb_runtime_adopt(a->rt, fresh);           /* same object: the kernel's handle */
    int restored = 0;
    if (a->aside) {
        int br = app_back_from_aside(sh, a);
        if (br == -12) {
            nb_runtime_park(a->rt);                /* as it was: parked, its state on the card */
            return last_try ? -1 : 1;
        }
        restored = br == 0;
    }
    size_t mem_size = nb_runtime_mem_size(a->rt);
    if (mem_size == 0) {
        uint8_t z = 0;
        (void)nb_runtime_mem_write(a->rt, 0, &z, 1);
        mem_size = nb_runtime_mem_size(a->rt);
    }
    bridge_place(a, mem_size);
    g_waking = 1;
    native_compile(sh, a, a->src);
    g_waking = 0;
    a->parked = 0;
#ifdef NEOS_MEM_TRACE
    mt_note_wake(a);
#endif
    if (a->init_fn && !restored) a->init_held = 1;   /* runs before the call (shell_wasm_invoker) */
    if (sh->cfg.log_sink != 2) fprintf(stderr, "[wake] %s\n", a->name);
    return 0;
}

/* Why the last shell_load_nb_source failed, in words ("" if it did
 * not): card_load_one keeps it in the list of modules not loaded. */
static char g_load_why[96];
#define LOAD_WHY(...) snprintf(g_load_why, sizeof g_load_why, __VA_ARGS__)

/* `// writes:`, `// core:` and `// load:` from the header, told to the
 * kernel (a module loaded whole or lazily alike). */
static void app_header_hints(shell_t* sh, const char* name, const char* src) {
    /* `// writes: f g`: calling f or g changes this module's file, so a
     * call from another module is a change to it (counted; refused when
     * the caller's clamp is own or hard). */
    {
        char wv[256];
        if (header_value(src, "writes", wv, sizeof wv)) {
            char* p = wv;
            while (*p) {
                while (*p == ' ') p++;
                char* q = p;
                while (*q && *q != ' ') q++;
                char c = *q;
                *q = 0;
                if (*p) kernel_mark_writes(sh->k, name, p);
                *q = c;
                p = q;
            }
        }
    }

    /* Where it runs: `// core: N` and `// load: heavy` are hints; the
     * kernel decides (kernel_balance). */
    {
        char hv[32];
        int core_hint = -1, heavy = 0;
        if (header_value(src, "core", hv, sizeof hv) && hv[0] >= '0' && hv[0] <= '9')
            core_hint = atoi(hv);
        if (header_value(src, "load", hv, sizeof hv) && !strncmp(hv, "heavy", 5))
            heavy = 1;
        if (core_hint >= 0 || heavy) kernel_place(sh->k, name, core_hint, heavy);
    }

}

/* The file is the whole truth: its text kept, its footer and data blocks
 * read from its end. 0, or -1 no memory. */
static int app_keep_text(app_t* a, const char* src) {
    /* The file is the whole truth: keep its text, and read the Cas10
     * footer and data blocks from its end. */
    a->src = strdup(src);
    cas10_parse(a, src);
    /* NEos is user driven: a FOREIGN module starts closed, whatever its
     * own footer says (`open: 1` had the desktop start it at every boot).
     * The forge's programs are started by the person (IDE, RUN). */
    if (g_load_foreign && !g_load_forge) {
        const char* o = cas10_get(a, "open");
        if (o && strcmp(o, "0") != 0) cas10_set(a, "open", "0");
    }
    a->c10_dirty = 0;
    data_load(a, src);
    /* with a block left in the file, only the code part of the text is
     * kept (the blocks and the footer are held apart anyway) */
    for (int b = 0; a->src && b < a->n_blk; b++)
        if (a->blk[b].lazy) {
            size_t cl = code_length(a->src);
            a->src[cl] = 0;
            char* shrunk = realloc(a->src, cl + 1);
            if (shrunk) a->src = shrunk;
            break;
        }

    return a->src ? 0 : -1;
}

/* Lazy load (2026-12-06, the person: "lazy load?"): a module of the
 * system's whose footer says `park: 1`, or that would be parked at load
 * anyway (lazy_wanted: not open, not a service, system tool, device or
 * input), is not parsed, checked or built at boot. Its exported functions are found by a scan of its lines
 * (export_scan.h, checked against the parser on every module in make
 * check), registered, and it is parked; the checker, the bytecode, the
 * binding of its calls and its native code come at its first call
 * (app_wake_try). Not for: FOREIGN modules (their limits are counted
 * from the parse), the first modules (boot screen), `unload: no`, an
 * open window, a format other than nb. */
static const char* footer_value(const char* src, const char* key, char* out, size_t max) {
    const char* f = NULL;
    for (const char* q = strstr(src, "// cas10:"); q; q = strstr(q + 1, "// cas10:")) f = q;
    if (!f) return NULL;
    size_t kl = strlen(key);
    for (const char* q = f; (q = strstr(q, "\n// ")) != NULL; q++) {
        if (!strncmp(q + 4, key, kl) && q[4 + kl] == ':') {
            const char* v = q + 5 + kl;
            while (*v == ' ') v++;
            size_t n = 0;
            while (v[n] && v[n] != '\n' && v[n] != '\r' && n + 1 < max) n++;
            while (n && v[n - 1] == ' ') n--;
            memcpy(out, v, n); out[n] = 0;
            return out;
        }
    }
    return NULL;
}
static int lazy_wanted(shell_t* sh, const char* src) {
    char v[32];
    if (!sh->cfg.park || g_load_foreign || g_loading_first) return 0;
    if (header_value(src, "format", v, sizeof v) && strcmp(v, "nb") != 0) return 0;
    if (header_value(src, "unload", v, sizeof v) && !strncmp(v, "no", 2)) return 0;
    if (footer_value(src, "open", v, sizeof v) && atoi(v) != 0) return 0;
    if (footer_value(src, "park", v, sizeof v) && atoi(v) == 1) return 1;
    /* the rest by app_lazy_at_load's rules (the person, 2026-12-06: "all
     * lazy but icons need to show"; the icons come from the footer and
     * the registered names, both there): a service stays (the desktop's
     * first paint calls them), and the system's own parts (system tools,
     * devices, input) may need their init at boot (a background job, a
     * saved network) */
    if (!header_value(src, "category", v, sizeof v)) return 0;
    if (!strcmp(v, "service") || !strcmp(v, "system") || !strcmp(v, "device") ||
        !strcmp(v, "input")) return 0;
    return 1;
}
static int app_load_lazy(shell_t* sh, app_t* a, const char* name, const char* src) {
    export_fn* ef = NULL;
    int ne = export_scan(src, &ef);
    if (ne < 0) { LOAD_WHY("no memory to read its functions"); return -1; }
    a->rt = nb_runtime_new_parked();
    if (!a->rt) { free(ef); LOAD_WHY("no memory"); return -1; }
    int rc = kernel_register_module(sh->k, name, MODULE_APP, a->rt);
    if (rc != K_OK) { free(ef); LOAD_WHY("the kernel refused it: %s", kernel_strerror(rc)); return -1; }
    kernel_set_domain(sh->k, name, kernel_system_domain(sh->k));
    int nexp = 0;
    char fn[128];
    for (int i = 0; i < ne; i++) {
        if (!ef[i].exported) continue;
        int l = ef[i].name_len < (int)sizeof fn - 1 ? ef[i].name_len : (int)sizeof fn - 1;
        memcpy(fn, ef[i].name, (size_t)l); fn[l] = 0;
        char other[64];
        if (kernel_provider(sh->k, fn, other, sizeof other) > 0)
            fprintf(stderr, "[modules] %s exports %s, which %s already provides: "
                    "calls by that name are refused\n", name, fn, other);
        if (register_app_function(sh, a, fn, ef[i].n_params, ef[i].returns) != K_OK) {
            free(ef); LOAD_WHY("its function %s could not be registered", fn); return -1;
        }
        if (!strcmp(fn, "tick")) a->has_tick = 1;
        if (!strcmp(fn, "init")) a->has_init = 1;
        nexp++;
    }
    kernel_mark_ready(sh->k, name);
    app_header_hints(sh, name, src);
    if (app_keep_text(a, src) != 0) { free(ef); return -1; }
    /* its functions as the load table writes them (export_scan reads
     * them back): "export func NAME [->]" and a "param p" line each */
    {
        size_t need = 1;
        for (int i = 0; i < ne; i++)
            if (ef[i].exported) need += (size_t)ef[i].name_len + 20 + (size_t)ef[i].n_params * 8;
        free(a->idx_ex);
        a->idx_ex = malloc(need);
        if (a->idx_ex) {
            size_t o = 0;
            for (int i = 0; i < ne; i++) {
                if (!ef[i].exported) continue;
                o += (size_t)sprintf(a->idx_ex + o, "export func %.*s%s\n", ef[i].name_len, ef[i].name,
                                     ef[i].returns ? " ->" : "");
                for (int k = 0; k < ef[i].n_params; k++) { memcpy(a->idx_ex + o, "param p\n", 8); o += 8; }
            }
            a->idx_ex[o] = 0;
        }
    }
    /* its init, by the same rules as a module loaded whole */
    {
        char iv[128];
        const char* pick = NULL;
        int header_present = strstr(src, "// init:") != NULL;
        if (header_value(src, "init", iv, sizeof iv) && iv[0]) pick = iv;
        else if (!header_present) {
            if (a->has_init) pick = "init";
            else {
                int found = 0;
                for (int i = 0; i < ne; i++) {
                    if (!ef[i].exported || ef[i].n_params != 0 || ef[i].name_len <= 5) continue;
                    if (!memcmp(ef[i].name + ef[i].name_len - 5, "_init", 5)) {
                        int l = ef[i].name_len < (int)sizeof iv - 1 ? ef[i].name_len : (int)sizeof iv - 1;
                        memcpy(iv, ef[i].name, (size_t)l); iv[l] = 0;
                        pick = iv; found++;
                    }
                }
                if (found != 1) pick = NULL;
            }
        }
        if (pick)
            for (int i = 0; i < ne; i++)
                if (ef[i].exported && ef[i].n_params == 0 && ef[i].name_len == (int)strlen(pick) &&
                    !memcmp(ef[i].name, pick, (size_t)ef[i].name_len)) { a->init_fn = strdup(pick); break; }
    }
    free(ef);
    a->foreign = 0;
    a->lazy = 1;
    app_park(sh, a);
    if (sh->cfg.log_sink != 2)
        fprintf(stderr, "[lazy] %s: %d functions, checked and built at its first call\n", name, nexp);
    return 0;
}
/* The checker at a lazy module's first wake: 0 passed, -1 refused (said). */
static int app_lazy_check(shell_t* sh, app_t* a, nb_module* mod) {
    nb_validation* val = nb_validate_known(mod, sh->host_bindings, sh->n_host_bindings);
    int nerr = val ? nb_validation_error_count(val) : 1;
    if (nerr > 0) {
        const nb_issue* first = NULL;
        for (int i = 0; val && i < nb_validation_count(val) && !first; i++) {
            const nb_issue* is = nb_validation_issue(val, i);
            if (is && is->sev == NB_SEV_ERROR) first = is;
        }
        printf("[nb] %s refused by the checker at its first call (%d error%s)%s%s:%d: %s\n",
               a->name, nerr, nerr == 1 ? "" : "s", first ? ", first: " : "",
               first && first->func ? first->func : "", first ? first->line : 0,
               first ? first->message : "");
    }
    nb_validation_free(val);
    return nerr > 0 ? -1 : 0;
}

int shell_load_nb_source(shell_t* sh, const char* name, const char* src) {
    g_load_why[0] = 0;
    if (!sh || !name || !src) return -1;
    /* a module comes: something changed (the desktop looks then) */
    g_dirty_seq++;

    app_t* a = alloc_app_slot(sh);
    if (!a) { LOAD_WHY("no memory for its entry"); return -1; }
    memset(a, 0, sizeof(app_t));
    a->name = strdup(name);
    if (!a->name) goto fail;

    if (lazy_wanted(sh, src)) {
        if (app_load_lazy(sh, a, name, src) != 0) goto fail;
        return 0;
    }

    a->mod = nb_parse(src, name);
    /* The Cas9 header says what the body is. Only NB text is compiled
     * here. A module of any other format (a picture, say) carries its
     * content in data blocks and is registered like any module; the
     * decoder module its header names is what reads and shows it, so a
     * format with no decoder named cannot be loaded. */
    if (a->mod) {
        const nb_meta* meta = nb_module_meta(a->mod);
        if (meta && meta->format && strcmp(meta->format, "nb") != 0 &&
            (!meta->decoder || !meta->decoder[0] || !strcmp(meta->decoder, "kernel"))) {
            fprintf(stderr, "shell: %s is format '%s' and names no decoder module\n",
                    name, meta->format);
            LOAD_WHY("format %s names no decoder module", meta->format);
            goto fail;
        }
    }
    if (!a->mod || nb_module_error_count(a->mod) > 0) {
        const nb_error* e0 = a->mod ? nb_module_error(a->mod, 0) : NULL;
        if (!a->mod) LOAD_WHY("no memory to read its text");
        else LOAD_WHY("line %d: %s", e0 ? e0->line : 0, e0 ? e0->message : "parse error");
        if (sh->cfg.log_sink != 2) {
            fprintf(stderr, "shell: parse errors in %s:\n", name);
            for (int i = 0; a->mod && i < nb_module_error_count(a->mod); i++) {
                const nb_error* e = nb_module_error(a->mod, i);
                if (e) fprintf(stderr, "  line %d: %s\n", e->line, e->message);
            }
        }
        goto fail;
    }

    /* The checker, before anything of it can run: a module it finds an
     * error in is not loaded (nesting deeper than the interpreter allows,
     * a jump label outside its blocks, stack misuse: see nb_validate.c).
     * Warnings are not refusals. */
    const nb_meta* vmeta = a->mod ? nb_module_meta(a->mod) : NULL;
    if (a->mod && (!vmeta || !vmeta->format || !strcmp(vmeta->format, "nb"))) {
        /* the host functions every module gets without an extern line
         * (code the Opcode compiler makes calls them so) */
        nb_validation* val = nb_validate_known(a->mod, sh->host_bindings, sh->n_host_bindings);
        int nerr = val ? nb_validation_error_count(val) : 1;
        if (nerr > 0) {
            /* always said, quiet loading or not: a refused module matters */
            const nb_issue* first = NULL;
            for (int i = 0; val && i < nb_validation_count(val) && !first; i++) {
                const nb_issue* is = nb_validation_issue(val, i);
                if (is && is->sev == NB_SEV_ERROR) first = is;
            }
            printf("[nb] %s refused by the checker (%d error%s)%s%s:%d: %s\n",
                   name, nerr, nerr == 1 ? "" : "s", first ? ", first: " : "",
                   first && first->func ? first->func : "", first ? first->line : 0,
                   first ? first->message : "");
            if (first) LOAD_WHY("refused by the checker, line %d: %s", first->line, first->message);
            else LOAD_WHY("refused by the checker");
            nb_validation_free(val);
            goto fail;
        }
        nb_validation_free(val);
    }

    a->bc = nb_emit_bytecode(a->mod, 1);
    if (!a->bc) { LOAD_WHY("no memory to build it"); goto fail; }

    int n_bindings = 0;
    nb_host_binding* bindings = app_make_externs(sh, a, a->mod, a->bc) == 0
                              ? app_bindings(sh, a, &n_bindings) : NULL;
    if (!bindings) goto fail;

    nb_rt_backend actual;
    a->rt = nb_runtime_load(NB_RT_BACKEND_INTERP, a->bc,
                            bindings, n_bindings, &actual);
    free(bindings);
    if (!a->rt) {
        if (sh->cfg.log_sink != 2) {
            fprintf(stderr, "shell: runtime load failed for %s\n", name);
        }
        LOAD_WHY("no memory for its program");
        goto fail;
    }

    /* A module outside the system's domain (FOREIGN, the forge): at most
     * 256 pages (16 MB) of memory, and all of them together at most 1024
     * pages (64 MB), so they cannot take the heap the system runs on
     * (seven such files took 320 MB of the 384 MB). */
    if (g_load_foreign) {
        static nb_mem_pool foreign_pool = { 0, 1024 };
        nb_runtime_set_mem_limits(a->rt, 256, &foreign_pool);
    }

    /* Honor the module's "// memory: N" header directive. Must happen
     * before any function call (which would lazily allocate 1 page). */
    {
        const nb_meta* meta = nb_module_meta(a->mod);
        if (meta && meta->memory > 0) nb_runtime_set_initial_pages(a->rt, meta->memory);
        char bv[24];
        /* a module's own instruction budget, only for the system's: a
         * FOREIGN file set itself 2^31 and froze every boot */
        if (!g_load_foreign && header_value(src, "budget", bv, sizeof(bv)))
            nb_runtime_set_budget(a->rt, atoi(bv));
    }

    /* Reserve the top 16 KB of the module's memory as the buffer-bridge
     * region. Cross-module calls that pass (addr, len) pairs into this
     * module copy the caller's bytes here. The module's own scratch
     * usage stays in the lower portion. For a 1-page (64 KB) module
     * that's 48 KB own + 16 KB bridge; for 2-page modules, 112 KB + 16 KB. */
    {
        size_t mem_size = nb_runtime_mem_size(a->rt);
        /* Force at least one allocation by touching the runtime. The
         * size_t we read above will be 0 if memory hasn't been allocated
         * yet; calling mem_size doesn't trigger ensure_memory. To force
         * allocation, do a no-op write at offset 0. */
        if (mem_size == 0) {
            uint8_t z = 0;
            (void)nb_runtime_mem_write(a->rt, 0, &z, 1);
            mem_size = nb_runtime_mem_size(a->rt);
        }
        bridge_place(a, mem_size);
    }

    /* A module outside the system's domain may bring at most 512
     * functions (the largest module has 133): one FOREIGN file filled
     * the kernel's table (16384 in all) and the system's next module
     * could not load. */
    if (g_load_foreign && nb_module_func_count(a->mod) > 512) {
        printf("[nb] %s refused: %d functions (a module not the system's may have 512)\n",
               name, nb_module_func_count(a->mod));
        goto fail;
    }

    /* Register the module and each exported function with the kernel. */
    int rc = kernel_register_module(sh->k, name, MODULE_APP, a->rt);
    if (rc != K_OK) { LOAD_WHY("the kernel refused it: %s", kernel_strerror(rc)); goto fail; }
    /* Its domain, before anything can call it (kernel.h "Domains"). The
     * kernel registers it with nobody's rights; a module from the card's
     * FOREIGN folder gets a new domain of its own, any other (MODULES,
     * the forge) the system's. If placing it fails it keeps nobody's. */
    if (g_load_foreign) {
        uint32_t d = kernel_new_domain(sh->k);
        if (d) kernel_set_domain(sh->k, name, d);
    } else {
        kernel_set_domain(sh->k, name, kernel_system_domain(sh->k));
    }

    int nf = nb_module_func_count(a->mod);
    for (int i = 0; i < nf; i++) {
        const nb_func* f = nb_module_func(a->mod, i);
        if (!f || !f->exported) continue;
        int n_params = f->n_params;
        int returns  = (f->ret != NB_T_NONE);
        /* Calls name only the function, so its name must be the only
         * one of its kind. Say so when another module has it already. */
        {
            char other[64];
            if (kernel_provider(sh->k, f->name, other, sizeof other) > 0)
                fprintf(stderr, "[modules] %s exports %s, which %s already provides: "
                        "calls by that name are refused\n", name, f->name, other);
        }
        if (register_app_function(sh, a, f->name, n_params, returns) != K_OK) {
            LOAD_WHY("its function %s could not be registered", f->name);
            goto fail;
        }
        if (!strcmp(f->name, "tick")) a->has_tick = 1;
        if (!strcmp(f->name, "init")) a->has_init = 1;
    }
    kernel_mark_ready(sh->k, name);

    app_header_hints(sh, name, src);

    if (app_keep_text(a, src) != 0) goto fail;

    /* Work out the module's init function; shell_init_modules calls it
     * once every module is registered, so inits may use other modules.
     *   1. `// init: fn` header (an empty header means "none")
     *   2. an export named `init`
     *   3. the only zero-parameter export ending in `_init` */
    {
        const nb_meta* meta = nb_module_meta(a->mod);
        const char* pick = NULL;
        int header_present = strstr(src, "// init:") != NULL;
        if (meta && meta->init && meta->init[0]) {
            pick = meta->init;
        } else if (!header_present) {
            if (a->has_init) pick = "init";
            else {
                int found = 0;
                for (int i = 0; i < nf; i++) {
                    const nb_func* f = nb_module_func(a->mod, i);
                    if (!f || !f->exported || f->n_params != 0) continue;
                    size_t L = strlen(f->name);
                    if (L > 5 && !strcmp(f->name + L - 5, "_init")) {
                        pick = f->name; found++;
                    }
                }
                if (found != 1) pick = NULL;
            }
        }
        const nb_func* pf = pick ? nb_module_find_func(a->mod, pick) : NULL;
        if (pf && pf->exported && pf->n_params == 0) a->init_fn = strdup(pick);
    }
    native_compile(sh, a, src);
    a->foreign = g_load_foreign;
    /* keep less (ramload step 2): the parsed text and the bytecode are
     * not used once the program is linked (nb_program_link copies what it
     * needs); the header is read from the text (hs_cas9_get) */
    nb_bytecode_free(a->bc); a->bc = NULL;
    nb_free(a->mod); a->mod = NULL;
    /* a module with no code (a folder, a picture, a document) never
     * runs: parked at once, it holds no memory page (64 KB each) */
    if ((app_parkable(sh, a) && !g_loading_first) ||
        (sh->cfg.park && a->rt && !a->temp && nb_runtime_export_count(a->rt) == 0) ||
        (app_lazy_at_load(sh, a) && !g_loading_first))
        app_park(sh, a);
    return 0;

fail:
    if (!g_load_why[0]) LOAD_WHY("no memory");
    if (a->rt) nb_runtime_free(a->rt);
    if (a->bc) nb_bytecode_free(a->bc);
    if (a->mod) nb_free(a->mod);
    free(a->name);
    for (int i = 0; i < a->n_fn_names; i++) free(a->fn_names[i]);
    free(a->fn_names);
    for (int i = 0; i < a->n_extern_ctxs; i++) {
        extern_ctx* ec = (extern_ctx*)a->extern_ctxs[i];
        if (ec) { free((void*)ec->mod); free((void*)ec->fn); free(ec); }
    }
    free(a->extern_ctxs);
    free(a->init_fn);
    free(a->src);
    for (int i = 0; i < a->n_blk; i++) free(a->blk[i].text);
    c10_free(a);
    free(a->idx_ex);
    kernel_unregister_module(sh->k, name);   /* no-op if never registered */
    memset(a, 0, sizeof(app_t));
    /* the entry stays in the table, empty: the next module takes it */
    return -1;
}

/* ─── Cas10: the footer ───────────────────────────────────────────── */

/* The shared parameters, in their order, with their current defaults:
 * every key offered to a module as a default (host_cas10_default, which
 * the register module calls for each of the defaults in turn, and the
 * settings module for a changed one), in the order first offered. Every
 * module keeps the shared keys in this order, then its own in the order
 * of its file, and its file is written so. Nothing here names the module
 * that holds the defaults. */
/* The pool of footer texts: each text once, counted by how many footer
 * places use it; gone when none does. */
typedef struct c10_node { struct c10_node* next; uint32_t ref, hash; char s[]; } c10_node;
#define C10_BUCKETS 1024
static c10_node* g_c10_pool[C10_BUCKETS];
static uint32_t c10_hash(const char* s, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ (uint8_t)s[i]) * 16777619u;
    return h;
}
static const char* c10_str(const char* s, size_t n) {
    uint32_t h = c10_hash(s, n);
    c10_node** b = &g_c10_pool[h % C10_BUCKETS];
    for (c10_node* e = *b; e; e = e->next)
        if (e->hash == h && !strncmp(e->s, s, n) && !e->s[n]) { e->ref++; return e->s; }
    c10_node* e = malloc(sizeof *e + n + 1);
    if (!e) return NULL;
    e->ref = 1; e->hash = h;
    memcpy(e->s, s, n); e->s[n] = 0;
    e->next = *b; *b = e;
    return e->s;
}
static void c10_unref(const char* s) {
    if (!s) return;
    c10_node* e = (c10_node*)(s - offsetof(c10_node, s));
    if (--e->ref) return;
    for (c10_node** b = &g_c10_pool[e->hash % C10_BUCKETS]; *b; b = &(*b)->next)
        if (*b == e) { *b = e->next; free(e); return; }
}
/* Set place i of a's footer (i == n_c10 adds one); 0, or -1 no room. */
static int c10_put(app_t* a, int i, const char* k, size_t kl, const char* v, size_t vl) {
    if (i == a->n_c10) {
        if (a->n_c10 >= CAS10_MAX) return -1;
        if (a->n_c10 == a->cap_c10) {
            int cap = a->cap_c10 ? a->cap_c10 + 8 : 8;
            c10_ent* n = realloc(a->c10, (size_t)cap * sizeof *n);
            if (!n) return -1;
            a->c10 = n; a->cap_c10 = cap;
        }
        a->c10[i].key = a->c10[i].val = NULL;
        a->c10[i].dflt = 0;
        a->n_c10++;
    }
    if (k) {
        const char* nk = c10_str(k, kl);
        if (!nk) return -1;
        c10_unref(a->c10[i].key); a->c10[i].key = nk;
    }
    const char* nv = c10_str(v, vl);
    if (!nv) return -1;
    c10_unref(a->c10[i].val); a->c10[i].val = nv;
    return 0;
}
static void c10_free(app_t* a) {
    for (int i = 0; i < a->n_c10; i++) { c10_unref(a->c10[i].key); c10_unref(a->c10[i].val); }
    free(a->c10);
    a->c10 = NULL; a->n_c10 = a->cap_c10 = 0;
}

static struct { char key[24]; char val[CAS10_VAL]; } g_shared[CAS10_MAX];
static int g_n_shared;
static int g_shared_gen;

static int shared_find(const char* key) {
    for (int i = 0; i < g_n_shared; i++)
        if (!strcmp(g_shared[i].key, key)) return i;
    return -1;
}

/* where a key goes: its place in the shared set, or after all of it */
static int c10_rank(const char* key) {
    int i = shared_find(key);
    return i >= 0 ? i : CAS10_MAX;
}

/* Put module a's parameters in order: the shared ones as in g_shared,
 * then its own, in the order they had (a stable sort). */
static void c10_order(app_t* a) {
    int rank[CAS10_MAX];
    int sorted = 1;
    for (int i = 0; i < a->n_c10; i++) {
        rank[i] = c10_rank(a->c10[i].key);
        if (i && rank[i] < rank[i - 1]) sorted = 0;
    }
    a->c10_gen = g_shared_gen;
    if (sorted) return;
    for (int i = 1; i < a->n_c10; i++) {
        int r = rank[i], j = i;
        c10_ent e = a->c10[i];
        while (j > 0 && rank[j - 1] > r) {
            a->c10[j] = a->c10[j - 1];
            rank[j] = rank[j - 1];
            j--;
        }
        a->c10[j] = e;
        rank[j] = r;
    }
}

/* Parse "// key: value" lines following a "// cas10:" line. Later
 * values replace earlier ones with the same key. */
static void chg_set_from(app_t* a, const char* v, size_t vl);
static void cas10_parse(app_t* a, const char* text) {
    const char* p = text;
    const char* mark = NULL;
    a->chg[0] = 0;
    a->chg_legacy = 1;
    for (const char* q; (q = strstr(p, "// cas10:")) != NULL; p = q + 9) mark = q;
    if (!mark) return;
    p = strchr(mark, '\n');
    while (p && *++p) {
        if (p[0] != '/' || p[1] != '/') break;
        const char* k = p + 2;
        while (*k == ' ') k++;
        const char* colon = k;
        while (*colon && *colon != ':' && *colon != '\n') colon++;
        const char* eol = strchr(p, '\n');
        if (*colon == ':') {
            const char* v = colon + 1;
            while (*v == ' ') v++;
            size_t kl = (size_t)(colon - k);
            size_t vl = eol ? (size_t)(eol - v) : strlen(v);
            while (vl > 0 && (v[vl-1] == ' ' || v[vl-1] == '\r')) vl--;
            if (kl == 7 && !strncmp(k, "changed", 7)) {
                chg_set_from(a, v, vl);
            } else if (kl > 0 && kl < 24 && vl < CAS10_VAL) {
                int i;
                for (i = 0; i < a->n_c10; i++)
                    if (strlen(a->c10[i].key) == kl && !strncmp(a->c10[i].key, k, kl)) break;
                if (c10_put(a, i, k, kl, v, vl) == 0) a->c10[i].dflt = 0;
            }
        }
        p = eol;
    }
}

/* The footer as it is written at the end of the file: every parameter
 * the module has, the shared ones first in their order, then its own.
 * A parameter it only received as a default is written too, so the file
 * always carries the full set. */
#define CAS10_LINE_PAD 40
static int cas10_text(const app_t* a, char* out, size_t max) {
    int n = snprintf(out, max, "// cas10: 1\n");
    for (int i = 0; i < a->n_c10 && n + 4 < (int)max; i++) {
        /* Each line is padded to a fixed width, so a value that gets
         * longer or shorter does not move the lines after it: the
         * change stays inside its own sector on the card. */
        int l = snprintf(out + n, max - (size_t)n, "// %s: %s", a->c10[i].key, a->c10[i].val);
        n += l;
        for (; l < CAS10_LINE_PAD && n + 2 < (int)max; l++) out[n++] = ' ';
        out[n++] = '\n';
    }
    /* Last, what changed while NEos ran. A legacy file keeps having no
     * such line until something changes. */
    if ((!a->chg_legacy || a->chg[0]) && n + CHG_MAX + 64 < (int)max) {
        int l = snprintf(out + n, max - (size_t)n, "// changed: %s%s%s",
                         a->chg_legacy ? "*" : "", a->chg_legacy && a->chg[0] ? " " : "", a->chg);
        n += l;
        for (; l < CAS10_LINE_PAD && n + 2 < (int)max; l++) out[n++] = ' ';
        out[n++] = '\n';
    }
    return n;
}

/* ─── changed: what the user changed ─────────────────────────────────
 * Every footer key a module (or the user, through winedit, settings, a
 * window move) changes while NEos runs, and every saved data block
 * written while it runs, is recorded by name in the module's footer
 * line `changed:` ("sides x y block:notes"). A default received from
 * cas10.nb (host_cas10_default) is not a change. An update merges by
 * it: what is listed keeps the card's value. */
static int chg_has_in(const char* list, const char* tok) {
    size_t tl = strlen(tok);
    for (const char* p = list; *p; ) {
        while (*p == ' ') p++;
        size_t l = 0;
        while (p[l] && p[l] != ' ') l++;
        if (l == tl && l && !strncmp(p, tok, l)) return 1;
        p += l;
    }
    return 0;
}
static int chg_has(const app_t* a, const char* tok) { return chg_has_in(a->chg, tok); }
static void chg_add(app_t* a, const char* tok) {
    size_t n = strlen(a->chg), tl = strlen(tok);
    if (!tl || chg_has(a, tok) || n + tl + 2 >= CHG_MAX) return;
    if (n) a->chg[n++] = ' ';
    memcpy(a->chg + n, tok, tl + 1);
}
static void chg_add_block(app_t* a, const char* blk) {
    char tok[32];
    snprintf(tok, sizeof tok, "block:%s", blk);
    chg_add(a, tok);
}
/* The `changed:` value as read from a file; `*` marks a legacy file. */
static void chg_set_from(app_t* a, const char* v, size_t vl) {
    char tok[48];
    a->chg[0] = 0;
    a->chg_legacy = 0;
    for (size_t i = 0; i < vl; ) {
        while (i < vl && v[i] == ' ') i++;
        size_t l = 0;
        while (i + l < vl && v[i + l] != ' ') l++;
        if (l && l < sizeof tok) {
            memcpy(tok, v + i, l); tok[l] = 0;
            if (!strcmp(tok, "*")) a->chg_legacy = 1;
            else chg_add(a, tok);
        }
        i += l;
    }
}

static const char* cas10_get(const app_t* a, const char* key) {
    for (int i = 0; i < a->n_c10; i++)
        if (!strcmp(a->c10[i].key, key)) return a->c10[i].val;
    return NULL;
}

static void cas10_set(app_t* a, const char* key, const char* val) {
    if (strlen(key) >= 24 || strlen(val) >= CAS10_VAL) return;
    int i;
    for (i = 0; i < a->n_c10; i++)
        if (!strcmp(a->c10[i].key, key)) break;
    if (i == a->n_c10) {
        if (c10_put(a, i, key, strlen(key), val, strlen(val))) return;
        c10_order(a);                   /* a new key goes to its place */
        a->c10_dirty = 1;
        g_dirty_seq++;
        return;
    } else if (!strcmp(a->c10[i].val, val)) {
        return;                         /* unchanged: not dirty */
    }
    if (c10_put(a, i, NULL, 0, val, strlen(val))) return;
    a->c10[i].dflt = 0;                 /* now the module's own value */
    a->c10_dirty = 1;
    g_dirty_seq++;
}

/* May the module running on this core set key of module a's footer to
 * val? Its clamp may forbid changing another module's file
 * (kernel_write_check); a write that changes something is counted. */
static shell_t* g_clamp_shell;
static int footer_write_ok(app_t* a, const char* key, const char* val) {
    const char* old = cas10_get(a, key);
    int changed = !old || strcmp(old, val) != 0;
    return !g_clamp_shell ||
           kernel_write_check(g_clamp_shell->k, a->name, changed) == K_OK;
}

/* ─── Calls when something has changed ───────────────────────────────
 * Nothing runs unless it is called, and nothing is looked at unless
 * something happened. host_on_change(fn, on) asks for fn (by its name:
 * whichever module provides it) to be called with no arguments the next
 * time the idle loop runs after something changed: a module saved a
 * change (host_dirty_seq), a module registered or left, a call was
 * refused, a clamp changed, or the user did something (a key, a click,
 * the pointer moved: at most once a second while it goes on, and once
 * more after it stops). No timer: while nobody does anything and nothing
 * changes, nothing runs. on 0 stops it. 0 done, -1 the table is full. */
#define INPUT_CHECK_MS 1000
static int      g_input_pending;
static int32_t  g_input_at;
static uint32_t g_input_seq;

void shell_note_input(void) { g_input_pending = 1; }

/* ms until user activity may run the checks again; -1 none waiting */
int shell_change_wait(shell_t* sh) {
    (void)sh;
    if (!g_input_pending) return -1;
    int32_t left = INPUT_CHECK_MS - (host_time_now_ms() - g_input_at);
    return left > 0 ? left : 0;
}
#define ONCHANGE_MAX 16
static struct { char fn[48]; uint32_t seen; } g_onchange[ONCHANGE_MAX];
static int g_n_onchange;

static int read_caller_str(uint32_t addr, char* out, size_t max);
static int hs_on_change(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user;
    char fn[48];
    int32_t rv = -1;
    if (n_args == 2 && read_caller_str((uint32_t)args[0].v.i32, fn, sizeof fn) == 0 && fn[0]) {
        int i = 0;
        while (i < g_n_onchange && strcmp(g_onchange[i].fn, fn)) i++;
        if (!args[1].v.i32) {
            if (i < g_n_onchange) g_onchange[i] = g_onchange[--g_n_onchange];
            rv = 0;
        } else if (i < ONCHANGE_MAX) {
            if (i == g_n_onchange) g_n_onchange++;
            snprintf(g_onchange[i].fn, sizeof g_onchange[i].fn, "%s", fn);
            g_onchange[i].seen = 0xFFFFFFFFu;     /* look once to begin with */
            rv = 0;
        }
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

void shell_change_run(shell_t* sh) {
    if (!sh) return;
    if (g_input_pending && shell_change_wait(sh) == 0) {
        g_input_pending = 0;
        g_input_at = host_time_now_ms();
        g_input_seq++;
    }
    uint32_t now = kernel_events(sh->k) + (uint32_t)g_dirty_seq + g_input_seq;
    for (int i = 0; i < g_n_onchange; i++) {
        if (g_onchange[i].seen == now) continue;
        char fn[48], mod[64];
        g_onchange[i].seen = now;
        memcpy(fn, g_onchange[i].fn, sizeof fn);
        if (kernel_provider(sh->k, fn, mod, sizeof mod) == 1)
            shell_call(sh, mod, fn, NULL, 0, NULL);
        if (i >= g_n_onchange) break;       /* the call changed the table */
    }
}

/* ─── Data blocks ─────────────────────────────────────────────────── */

static void app_blocks_back(app_t* a);
static int data_find(app_t* a, const char* name, int create) {
    if (a->blk_cut) app_blocks_back(a);
    for (int i = 0; i < a->n_blk; i++)
        if (!strcmp(a->blk[i].name, name)) return i;
    if (!create || a->n_blk >= DATA_MAX || strlen(name) >= 24 || !name[0]) return -1;
    int i = a->n_blk++;
    strcpy(a->blk[i].name, name);
    a->blk[i].text = NULL; a->blk[i].len = 0; a->blk[i].dirty = 0; a->blk[i].lazy = 0;
    return i;
}

static void data_set(app_t* a, int i, const char* text, int len) {
    char* nt = malloc((size_t)len + 1);
    if (!nt) return;
    memcpy(nt, text, (size_t)len);
    nt[len] = 0;
    free(a->blk[i].text);
    a->blk[i].text = nt;
    a->blk[i].len = len;
    a->blk[i].lazy = 0;
}

/* Bytes [off, off+n) of block i's text into out, from wherever it is:
 * memory, or (a lazy block) the module's file on the card, of which
 * only the lines holding the range are read. The number of bytes. */
static int data_read_at(app_t* a, int i, uint32_t off, char* out, uint32_t n) {
    if ((int)off >= a->blk[i].len || n == 0) return 0;
    if (n > (uint32_t)a->blk[i].len - off) n = (uint32_t)a->blk[i].len - off;
    if (!a->blk[i].lazy) {
        memcpy(out, a->blk[i].text + off, n);
        return (int)n;
    }
    if (!g_fat || !a->fname[0]) return 0;
    /* each line is "//| " + lw characters + "\n" in the file, and lw
     * characters + "\n" in the text (no newline after the last) */
    uint32_t tw = (uint32_t)a->blk[i].lw + 1, fw = tw + 4;
    uint32_t l0 = off / tw, l1 = (off + n - 1) / tw;
    uint32_t span = (l1 - l0 + 1) * fw;
    if (a->blk[i].foff + l0 * fw + span > a->blk[i].foff + a->blk[i].fspan)
        span = a->blk[i].fspan - l0 * fw;
    char* f = malloc(span);
    uint32_t got = 0;
    if (!f) return 0;
    if (fat_read_at(g_fat, app_dir(a), a->fname, a->blk[i].foff + l0 * fw, (uint8_t*)f, span, &got, NULL) != 0) {
        free(f);
        return 0;
    }
    uint32_t done = 0;
    for (uint32_t t = off; done < n; t++, done++) {
        uint32_t line = t / tw - l0, col = t % tw;
        uint32_t at = line * fw + 4 + col;
        out[done] = at < got ? f[at] : 0;
    }
    free(f);
    return (int)done;
}

/* Read the data blocks written in the file. Names listed in the footer's
 * `data` parameter but missing from the file become empty blocks. */
static void data_load(app_t* a, const char* src) {
    const char* p = src;
    while ((p = strstr(p, "// data ")) != NULL) {
        if (p != src && p[-1] != '\n') { p += 8; continue; }
        const char* nm = p + 8;
        const char* eol = strchr(nm, '\n');
        size_t nl = eol ? (size_t)(eol - nm) : strlen(nm);
        while (nl > 0 && (nm[nl-1] == ' ' || nm[nl-1] == '\r')) nl--;
        char name[24];
        /* a block's name is one word: "// data line of A ..." in a
         * comment is not a block */
        if (nl == 0 || nl >= sizeof(name) || !eol || memchr(nm, ' ', nl)) { p = nm; continue; }
        memcpy(name, nm, nl); name[nl] = 0;
        /* measure first: its size, and whether every line but the last
         * is as long as the first */
        const char* first = eol + 1;
        if (!strncmp(first, "//@lazy ", 8)) {
            /* left in the file as it was read (card_read_lean) */
            unsigned fo = 0, fs = 0; int w = 0, la = 0, ln = 0;
            const char* e2 = strchr(first, '\n');
            int i = data_find(a, name, 1);
            if (i >= 0 && sscanf(first + 8, "%u %u %d %d %d", &fo, &fs, &w, &la, &ln) == 5 && ln > 0) {
                free(a->blk[i].text);
                a->blk[i].text = NULL;
                a->blk[i].lazy = 1;
                a->blk[i].foff = fo;
                a->blk[i].fspan = fs;
                a->blk[i].lw = w;
                a->blk[i].last = la;
                a->blk[i].lines = ln;
                a->blk[i].len = (ln - 1) * (w + 1) + la;
            }
            p = e2 ? e2 + 1 : first + strlen(first);
            continue;
        }
        const char* q = first;
        size_t total = 0;
        int lines = 0, lw = -1, last = 0, even = 1;
        while (!strncmp(q, "//|", 3)) {
            const char* l = q + 3;
            if (*l == ' ') l++;
            const char* e = strchr(l, '\n');
            int ll = (int)(e ? (size_t)(e - l) : strlen(l));
            if (ll > 0 && l[ll - 1] == '\r') even = 0;
            if (lw < 0) lw = ll;
            else if (last != lw) even = 0;      /* a short line before this one */
            if (q[3] != ' ') even = 0;
            last = ll;
            total += (size_t)ll + 1;
            lines++;
            if (!e) { even = 0; break; }
            q = e + 1;
        }
        int i = data_find(a, name, 1);
        if (i >= 0 && g_lazy_ok && even && lines > 0 && total > LAZY_MIN) {
            /* left in the file: only where it is */
            free(a->blk[i].text);
            a->blk[i].text = NULL;
            a->blk[i].lazy = 1;
            a->blk[i].foff = (uint32_t)(first - src);
            a->blk[i].fspan = (uint32_t)(q - first);
            a->blk[i].lw = lw;
            a->blk[i].last = last;
            a->blk[i].lines = lines;
            a->blk[i].len = (int)total - 1;
        } else if (i >= 0) {
            /* held in memory, in a buffer of its own size */
            char* buf = malloc(total + 1);
            int n = 0;
            for (const char* r = first; buf && !strncmp(r, "//|", 3); ) {
                const char* l = r + 3;
                if (*l == ' ') l++;
                const char* e = strchr(l, '\n');
                size_t ll = e ? (size_t)(e - l) : strlen(l);
                memcpy(buf + n, l, ll); n += (int)ll;
                buf[n++] = '\n';
                if (!e) break;
                r = e + 1;
            }
            if (n > 0) n--;                   /* no newline after the last line */
            if (buf) data_set(a, i, buf, n);
            free(buf);
        }
        p = q;
    }
    /* names listed in the footer */
    const char* list = cas10_get(a, "data");
    while (list && *list) {
        char name[24]; size_t nl = 0;
        while (list[nl] && list[nl] != ' ' && nl < sizeof(name) - 1) nl++;
        memcpy(name, list, nl); name[nl] = 0;
        data_find(a, name, 1);
        list += nl;
        while (*list == ' ') list++;
    }
    for (int i = 0; i < a->n_blk; i++) a->blk[i].dirty = 0;
}

/* READ LEAN (2026-12-05, swapcard step 1: a photo module of several MB
 * did not fit on the watch, the loader read the whole file first). A
 * module file read a piece at a time; a data block that data_load would
 * leave in the file anyway (every line as long as the first, over
 * LAZY_MIN) is not copied: one line "//@lazy FOFF FSPAN LW LAST LINES"
 * stands in its place, and data_load makes the block from it exactly as
 * from the lines. RAM holds the code, the footer and the small blocks. */
#define LEAN_PIECE (32 * 1024)
typedef struct { char* t; size_t n, cap; int bad; } lean_buf;
static int lean_room(lean_buf* b, size_t n) {
    if (b->bad) return 0;
    if (b->n + n + 1 > b->cap) {
        size_t c = b->cap ? b->cap : 64 * 1024;
        while (b->n + n + 1 > c) c *= 2;
        char* t = realloc(b->t, c);
        if (!t) { b->bad = 1; return 0; }
        b->t = t; b->cap = c;
    }
    return 1;
}
static void lean_put(lean_buf* b, const char* s, size_t n) {
    if (!lean_room(b, n)) return;
    memcpy(b->t + b->n, s, n);
    b->n += n;
    b->t[b->n] = 0;
}
/* is this line "// data NAME" (one word), as data_load takes it */
static int lean_data_line(const char* l, size_t ll) {
    if (ll < 9 || strncmp(l, "// data ", 8)) return 0;
    const char* nm = l + 8;
    size_t nl = ll - 8;
    while (nl > 0 && (nm[nl-1] == ' ' || nm[nl-1] == '\r' || nm[nl-1] == '\n')) nl--;
    return nl > 0 && nl < 24 && !memchr(nm, ' ', nl);
}
static char* card_read_lean(fat_fs* fs, const char* dir, const char* fname,
                            uint32_t size, uint32_t* out_len) {
    lean_buf o = {0};
    char* piece = malloc(LEAN_PIECE + 1);
    char* line = NULL;                 /* a line longer than what is left of a piece */
    size_t line_n = 0, line_cap = 0;
    if (!piece) return NULL;
    int in_blk = 0, dropped = 0, lines = 0, lw = -1, last = 0, even = 1;
    size_t total = 0, blk_out = 0;
    uint32_t blk_foff = 0, pos = 0;    /* pos: file offset of the next byte */
    uint32_t line_off = 0;             /* file offset where the line starts */
    int fail = 0;
    while (!fail) {
        uint32_t got = 0;
        if (pos < size &&
            fat_read_at(fs, dir, fname, pos, (uint8_t*)piece, LEAN_PIECE, &got, NULL) != 0) { fail = 1; break; }
        int eof = got == 0;
        size_t i = 0;
        while (!eof && i < got) {
            /* gather one line (it may run into the next piece) */
            char* nlp = memchr(piece + i, '\n', got - i);
            size_t take = nlp ? (size_t)(nlp - (piece + i)) + 1 : got - i;
            if (line_n + take + 1 > line_cap) {
                size_t c = line_cap ? line_cap * 2 : 1024;
                while (line_n + take + 1 > c) c *= 2;
                char* t = realloc(line, c);
                if (!t) { fail = 1; break; }
                line = t; line_cap = c;
            }
            memcpy(line + line_n, piece + i, take);
            line_n += take;
            line[line_n] = 0;
            i += take;
            if (!nlp && pos + i < size) continue;      /* the rest in the next piece */
            /* a whole line (or the file's last, with no newline) */
            for (;;) {
                if (in_blk && !strncmp(line, "//|", 3)) {
                    const char* l = line + 3;
                    if (*l == ' ') l++;
                    int has_nl = line[line_n - 1] == '\n';
                    int ll = (int)(line + line_n - l) - has_nl;
                    if (ll > 0 && l[ll - 1] == '\r') even = 0;
                    if (lw < 0) lw = ll;
                    else if (last != lw) even = 0;
                    if (line[3] != ' ') even = 0;
                    if (!has_nl) even = 0;
                    last = ll;
                    total += (size_t)ll + 1;
                    lines++;
                    if (!dropped) {
                        lean_put(&o, line, line_n);
                        if (even && total > LAZY_MIN) { dropped = 1; o.n = blk_out; if (o.t) o.t[o.n] = 0; }
                    } else if (!even) {
                        /* not even after all: its lines are wanted in RAM */
                        uint32_t n = line_off + (uint32_t)line_n - blk_foff, g = 0;
                        size_t at = o.n;
                        if (!lean_room(&o, n)) { fail = 1; break; }
                        if (fat_read_at(fs, dir, fname, blk_foff, (uint8_t*)o.t + at, n, &g, NULL) != 0 || g != n) { fail = 1; break; }
                        o.n = at + n; o.t[o.n] = 0;
                        dropped = 0;
                    }
                    break;
                }
                if (in_blk) {
                    /* the block ended before this line */
                    if (dropped) {
                        char ph[96];
                        int k = snprintf(ph, sizeof ph, "//@lazy %u %u %d %d %d\n",
                                         (unsigned)blk_foff, (unsigned)(line_off - blk_foff), lw, last, lines);
                        lean_put(&o, ph, (size_t)k);
                    }
                    in_blk = 0;
                    continue;                          /* the line itself, as any other */
                }
                lean_put(&o, line, line_n);
                if (lean_data_line(line, line_n) && line[line_n - 1] == '\n') {
                    in_blk = 1; dropped = 0; lines = 0; lw = -1; last = 0; even = 1; total = 0;
                    blk_out = o.n;
                    blk_foff = line_off + (uint32_t)line_n;
                }
                break;
            }
            line_off += (uint32_t)line_n;
            line_n = 0;
        }
        pos += got;
        if (eof || pos >= size) {
            if (!fail && in_blk && dropped) {
                char ph[96];
                int k = snprintf(ph, sizeof ph, "//@lazy %u %u %d %d %d\n",
                                 (unsigned)blk_foff, (unsigned)(line_off - blk_foff), lw, last, lines);
                lean_put(&o, ph, (size_t)k);
            }
            break;
        }
    }
    free(piece);
    free(line);
    if (fail || o.bad || !o.t) { free(o.t); return NULL; }
    if (out_len) *out_len = (uint32_t)o.n;
    char* t = realloc(o.t, o.n + 1);
    return t ? t : o.t;
}

/* ─── Saving: a module is saved into its own .nb file ─────────────── */

#define CARD_DIR      "MODULES"
#define FILE_MAX      (160 * 1024)

/* Where the code ends and the trailing data blocks / footer begin. */
static size_t code_length(const char* src) {
    const char* foot = NULL;
    for (const char* q = src; (q = strstr(q, "// cas10:")) != NULL; q += 9)
        if (q == src || q[-1] == '\n') foot = q;
    size_t end = foot ? (size_t)(foot - src) : strlen(src);
    /* the first data block before the footer: a line "// data NAME"
     * (one word), its "//|" lines, and "// end NAME" right after them.
     * A comment that only starts with "// data " is code. */
    for (const char* q = src; (q = strstr(q, "// data ")) != NULL && (size_t)(q - src) < end; q += 8) {
        if (q != src && q[-1] != '\n') continue;
        const char* nm = q + 8;
        size_t nl = 0;
        while (nm[nl] && nm[nl] != '\n' && nm[nl] != ' ' && nm[nl] != '\r') nl++;
        const char* l = nm + nl;
        while (*l == ' ' || *l == '\r') l++;
        if (nl == 0 || nl >= 24 || *l != '\n') continue;
        l++;
        while (!strncmp(l, "//|", 3) || !strncmp(l, "//@lazy ", 8)) {
            const char* e = strchr(l, '\n');
            if (!e) break;
            l = e + 1;
        }
        if (!strncmp(l, "// end ", 7) && !strncmp(l + 7, nm, nl) &&
            (l[7 + nl] == '\n' || l[7 + nl] == ' ' || l[7 + nl] == '\r' || !l[7 + nl]) &&
            (size_t)(l - src) < end) {
            end = (size_t)(q - src);
            break;
        }
    }
    while (end > 0 && (src[end-1] == '\n' || src[end-1] == ' ' || src[end-1] == '\r')) end--;
    return end;
}

/* The module's file as it should be on the card: its code, then its data
 * blocks, then its Cas10 footer. Returns the length, or -1 if too big. */
/* holes (save_lean): a lazy block's lines are not copied; where they go
 * in out and which block is noted (at most DATA_MAX). */
static int compose_file_h(const app_t* a, char* out, size_t max, int* hole_at, int* hole_blk, int* n_holes);
static int compose_file(const app_t* a, char* out, size_t max) {
    return compose_file_h(a, out, max, NULL, NULL, NULL);
}
static int compose_file_h(const app_t* a, char* out, size_t max, int* hole_at, int* hole_blk, int* n_holes) {
    if (n_holes) *n_holes = 0;
    if (a->src_cut) return -1;          /* its code is in its file, not here */
    size_t n = code_length(a->src);
    if (n + 64 > max) return -1;
    memcpy(out, a->src, n);
    out[n++] = '\n';
    for (int b = 0; b < a->n_blk; b++) {
        if (a->blk[b].name[0] == '~') continue;      /* working block: not saved */
        if (a->blk[b].lazy) {
            /* still in the file on the card: its lines, as they are */
            if (hole_at) {
                if (n + 128 > max) return -1;
                n += (size_t)snprintf(out + n, max - n, "\n// data %s\n", a->blk[b].name);
                hole_at[*n_holes] = (int)n;
                hole_blk[*n_holes] = b;
                (*n_holes)++;
                n += (size_t)snprintf(out + n, max - n, "// end %s\n", a->blk[b].name);
                continue;
            }
            if (n + a->blk[b].fspan + 128 > max || !g_fat) return -1;
            n += (size_t)snprintf(out + n, max - n, "\n// data %s\n", a->blk[b].name);
            uint32_t got = 0;
            if (fat_read_at(g_fat, app_dir(a), a->fname, a->blk[b].foff, (uint8_t*)out + n,
                            a->blk[b].fspan, &got, NULL) != 0 || got != a->blk[b].fspan) return -1;
            n += got;
            n += (size_t)snprintf(out + n, max - n, "// end %s\n", a->blk[b].name);
            continue;
        }
        const char* txt = a->blk[b].text ? a->blk[b].text : "";
        if (n + (size_t)a->blk[b].len * 2 + 128 > max) return -1;
        n += (size_t)snprintf(out + n, max - n, "\n// data %s\n", a->blk[b].name);
        const char* l = txt;
        for (;;) {
            const char* e = strchr(l, '\n');
            size_t ll = e ? (size_t)(e - l) : strlen(l);
            if (n + ll + 8 > max) return -1;
            memcpy(out + n, "//| ", 4); n += 4;
            memcpy(out + n, l, ll); n += ll;
            out[n++] = '\n';
            if (!e) break;
            l = e + 1;
        }
        n += (size_t)snprintf(out + n, max - n, "// end %s\n", a->blk[b].name);
    }
    if (n + CAS10_MAX * (CAS10_VAL + 48) + CHG_MAX + 128 > max) return -1;
    out[n++] = '\n';
    n += (size_t)cas10_text(a, out + n, max - n);
    return (int)n;
}

/* Pick an unused 8.3 file name for a module that has no file yet. */
static void pick_fname(shell_t* sh, app_t* a) {
    char base[9];
    int o = 0;
    for (const char* p = a->name; *p && o < 8; p++) {
        char c = *p;
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) c = '_';
        base[o++] = c;
    }
    base[o] = 0;
    snprintf(a->fname, sizeof(a->fname), "%s.NB", base);
    for (int i = 1; i < 100; i++) {
        int taken = fat_exists(sh->card, CARD_DIR, a->fname);
        for (int j = 0; j < sh->n_apps && !taken; j++)
            taken = (sh->apps[j]) != a && (*sh->apps[j]).name &&
                    !strcmp((*sh->apps[j]).fname, a->fname);
        if (!taken) return;
        base[o > 5 ? 5 : o] = 0;
        snprintf(a->fname, sizeof(a->fname), "%s~%d.NB", base, i);
    }
}

/* SAVING AROUND THE LARGE BLOCKS (2026-12-05, swapcard step 1: opening
 * a 4.7 MB photo on the watch changed its footer, and saving composed the
 * whole file in RAM: "no memory to save"). The file is composed without
 * the lines of its lazy blocks (holes). If every hole falls where its
 * block already is and the file is not shorter (the usual case: footer
 * values are padded; a new key only adds to the end), only the parts
 * between them are written over (the end added to), and
 * of those only the sectors that changed. Otherwise the new file is built
 * on the card in SAVE.TMP a piece at a time (the blocks copied from the
 * old file) and copied back over it. RAM holds the small parts only. */
#define SAVE_TMP "SAVE.TMP"
static int card_copy(fat_fs* fs, const char* sdir, const char* sname, uint32_t off, uint32_t n,
                     const char* ddir, const char* dname, int first) {
    char* buf = malloc(LEAN_PIECE);
    int rc = buf ? 0 : -1;
    while (rc == 0 && n > 0) {
        uint32_t k = n < LEAN_PIECE ? n : LEAN_PIECE, got = 0;
        if (fat_read_at(fs, sdir, sname, off, (uint8_t*)buf, k, &got, NULL) != 0 || got != k) rc = -1;
        else if ((first ? fat_write(fs, ddir, dname, (uint8_t*)buf, k)
                        : fat_append(fs, ddir, dname, (uint8_t*)buf, k)) != 0) rc = -1;
        first = 0;
        off += k; n -= k;
    }
    free(buf);
    return rc;
}
static int save_lean(shell_t* sh, app_t* a) {
    size_t need = strlen(a->src) + CAS10_MAX * (CAS10_VAL + 48) + CHG_MAX + 384;
    for (int k = 0; k < a->n_blk; k++)
        need += (a->blk[k].lazy ? 0 : (size_t)a->blk[k].len * 2) + 128;
    char* out = malloc(need);
    int hole_at[DATA_MAX], hole_blk[DATA_MAX], nh = 0;
    if (!out) return -1;
    int n = compose_file_h(a, out, need, hole_at, hole_blk, &nh);
    if (n < 0) { free(out); return -1; }
    const char* dir = app_dir(a);
    uint32_t size = 0, got = 0, total = (uint32_t)n;
    char probe[1];
    if (fat_read_at(sh->card, dir, a->fname, 0, (uint8_t*)probe, 0, &got, &size) != 0) { free(out); return -1; }
    /* where each block's lines land in the new file */
    uint32_t newoff[DATA_MAX];
    int same = 1;
    for (int h = 0; h < nh; h++) {
        newoff[h] = (uint32_t)hole_at[h] + total - (uint32_t)n;   /* before adding this one */
        total += a->blk[hole_blk[h]].fspan;
        if (newoff[h] != a->blk[hole_blk[h]].foff) same = 0;
    }
    /* the blocks where they are and the file only longer (the footer grew:
     * a new key): the end is written over and the rest added after it */
    if (total < size) same = 0;
    uint32_t w0 = sh->card->sectors_written, s0 = sh->card->sectors_same;
    int rc = 0;
    if (same) {
        /* the parts between the blocks, over what is there */
        int from = 0;
        for (int h = 0; h <= nh && rc == 0; h++) {
            int to = h < nh ? hole_at[h] : n;
            uint32_t at = h < nh ? newoff[h] - (uint32_t)(to - from) : total - (uint32_t)(to - from);
            uint32_t k = (uint32_t)(to - from), in = at < size ? size - at : 0;
            if (in > k) in = k;
            if (in && fat_write_at(sh->card, dir, a->fname, at, (uint8_t*)out + from, in) != 0) rc = -1;
            if (rc == 0 && k > in && fat_append(sh->card, dir, a->fname, (uint8_t*)out + from + in, k - in) != 0) rc = -1;
            from = to;
        }
    } else {
        /* built in SAVE.TMP, then copied over the module's file */
        int from = 0;
        fat_delete(sh->card, dir, SAVE_TMP);
        for (int h = 0; h <= nh && rc == 0; h++) {
            int to = h < nh ? hole_at[h] : n;
            if (to > from && (h == 0 ? fat_write(sh->card, dir, SAVE_TMP, (uint8_t*)out + from, (uint32_t)(to - from))
                                     : fat_append(sh->card, dir, SAVE_TMP, (uint8_t*)out + from, (uint32_t)(to - from))) != 0) rc = -1;
            if (rc == 0 && h < nh)
                rc = card_copy(sh->card, dir, a->fname, a->blk[hole_blk[h]].foff, a->blk[hole_blk[h]].fspan,
                               dir, SAVE_TMP, h == 0 && to == 0);
            from = to;
        }
        if (rc == 0) rc = card_copy(sh->card, dir, SAVE_TMP, 0, total, dir, a->fname, 1);
        fat_delete(sh->card, dir, SAVE_TMP);
        if (rc == 0) for (int h = 0; h < nh; h++) a->blk[hole_blk[h]].foff = newoff[h];
    }
    free(out);
    if (rc == 0)
        printf("[save] %s: %u of %u sectors written (its large blocks left in place)\n", a->name,
               (unsigned)(sh->card->sectors_written - w0),
               (unsigned)(sh->card->sectors_written - w0 + sh->card->sectors_same - s0));
    return rc;
}

static int app_dirty(const app_t* a) {
    if (a->c10_dirty || a->src_dirty) return 1;
    for (int b = 0; b < a->n_blk; b++) if (a->blk[b].dirty) return 1;
    return 0;
}

/* 1 if any module has changes waiting to be saved. */
int shell_cas10_pending(shell_t* sh) {
    for (int i = 0; i < sh->n_apps; i++)
        if ((*sh->apps[i]).name && app_dirty((sh->apps[i]))) return 1;
    return 0;
}

/* Save every changed module into its own file in the card's module
 * folder: code, data blocks and Cas10 footer together. Without a card
 * the changes stay in memory. Returns the number of files written. */
/* 1 while host_card_test has the card on the other controller: nothing
 * is saved then */
static int g_card_lent;

int shell_cas10_flush(shell_t* sh) {
    static char small[FILE_MAX];
    int wrote = 0;
    if (g_card_lent) return 0;
    for (int i = 0; i < sh->n_apps; i++) {
        app_t* a = (sh->apps[i]);
        if (!a->name || !app_dirty(a)) continue;
        a->c10_dirty = 0;
        a->src_dirty = 0;
        for (int b = 0; b < a->n_blk; b++) a->blk[b].dirty = 0;
        if (a->temp) continue;
        if (!sh->card || !a->src) continue;
        idx_stale(sh, a);
        int was_cut = a->src_cut;
        if (was_cut && app_src_full(sh, a) != 0) {
            fprintf(stderr, "shell: %s: its text could not be read again; not saved\n", a->name);
            continue;
        }
        /* large blocks left in the file: saved around them (save_lean) */
        int any_lazy = 0;
        for (int k = 0; k < a->n_blk; k++) if (a->blk[k].lazy) any_lazy = 1;
        if (any_lazy && a->fname[0]) {
            if (save_lean(sh, a) == 0) wrote++;
            else fprintf(stderr, "shell: could not save %s to %s\n", a->name, a->fname);
            if (was_cut) app_src_cut(sh, a);
            continue;
        }
        /* A large module is composed in a buffer of its own. */
        size_t need = strlen(a->src) + CAS10_MAX * (CAS10_VAL + 48) + CHG_MAX + 384;
        for (int k = 0; k < a->n_blk; k++)
            need += (a->blk[k].lazy ? (size_t)a->blk[k].fspan : (size_t)a->blk[k].len * 2) + 128;
        char* file = need <= sizeof(small) ? small : (char*)malloc(need);
        if (!file) { fprintf(stderr, "shell: no memory to save %s\n", a->name); continue; }
        int n = compose_file(a, file, need <= sizeof(small) ? sizeof(small) : need);
        if (n < 0) {
            fprintf(stderr, "shell: %s is too large to save\n", a->name);
            if (file != small) free(file);
            if (was_cut) app_src_cut(sh, a);
            continue;
        }
        if (!a->fname[0]) pick_fname(sh, a);
        uint32_t w0 = sh->card->sectors_written, s0 = sh->card->sectors_same;
        if (fat_write(sh->card, app_dir(a), a->fname, (const uint8_t*)file, (uint32_t)n) == 0) {
            wrote++;
            /* the lazy blocks moved within the file: where they are now */
            for (int k = 0; k < a->n_blk; k++) {
                if (!a->blk[k].lazy) continue;
                char hd[40];
                int hl = snprintf(hd, sizeof hd, "\n// data %s\n", a->blk[k].name);
                for (int q = 0; q + hl <= n; q++)
                    if (!memcmp(file + q, hd, (size_t)hl)) { a->blk[k].foff = (uint32_t)(q + hl); break; }
            }
            printf("[save] %s: %u of %u sectors written\n", a->name,
                   (unsigned)(sh->card->sectors_written - w0),
                   (unsigned)(sh->card->sectors_written - w0 + sh->card->sectors_same - s0));
            /* written: the file holds the text again, the copy can go */
            if (was_cut) app_src_cut(sh, a);
        }
        else
            fprintf(stderr, "shell: could not save %s to %s\n", a->name, a->fname);
        if (file != small) free(file);
    }
    return wrote;
}

/* How much memory is free, in KB (0: in all, 1: the largest block), for
 * a port that knows (the watch); -1 where it is not counted (the Pi). */
__attribute__((weak)) int shell_mem_room_kb(int which) { (void)which; return -1; }

/* A module's memory grows 4 KB at a time as it is touched (nb_interp.c).
 * Where the port says how much is free, growth never takes the last
 * MEM_KEEP_KB: what the system needs (a window, the radio, a module that
 * wakes). Short of that, the idle parked-kind modules go back first. */
#define MEM_KEEP_KB 256
static shell_t* g_room_shell;
static int g_keep_kb = MEM_KEEP_KB;   /* ramload's footer `keep` */
static int g_swap_on = 1;             /* ramload's footer `swap` */
static int g_aside_after_s = 30;      /* ramload's footer `aside_after`: idle this long first */

/* THE CARD STANDS IN FOR RAM (2026-12-05, swapcard; the person: "Low
 * mem: switch to ram disk until mem available"). Short of room, the
 * least recently used idle module is SET ASIDE: its state (globals and
 * the memory it holds) is written to the card, SWAP/Snnnn.MEM, and it is
 * parked (program, memory, native code freed: most of what a module
 * takes is its built program, not its memory). Its next call builds it
 * again from its text and reads the state back instead of running its
 * init: nothing is lost, unlike a plain park. The file goes then. A
 * module in a call, being grown, with no file, or `unload: no`, never.
 * Only while memory is short: the card is slower and wears. */
#define SWAP_DIR "SWAP"
static void swap_name(shell_t* sh, app_t* a, char out[16]) {
    int idx = 0;
    for (int i = 0; i < sh->n_apps; i++) if (sh->apps[i] == a) { idx = i; break; }
    snprintf(out, 16, "S%04d.MEM", idx % 10000);
}
typedef struct { fat_fs* fs; char name[16]; uint32_t at; int first; } swap_io;
static int swap_write(void* u, void* buf, size_t n) {
    swap_io* io = (swap_io*)u;
    int rc = io->first ? fat_write(io->fs, SWAP_DIR, io->name, buf, (uint32_t)n)
                       : fat_append(io->fs, SWAP_DIR, io->name, buf, (uint32_t)n);
    io->first = 0;
    io->at += (uint32_t)n;
    return rc;
}
static int swap_read(void* u, void* buf, size_t n) {
    swap_io* io = (swap_io*)u;
    uint32_t got = 0;
    if (fat_read_at(io->fs, SWAP_DIR, io->name, io->at, buf, (uint32_t)n, &got, NULL) != 0 || got != n) return -1;
    io->at += (uint32_t)n;
    return 0;
}
static int app_asideable(shell_t* sh, app_t* a) {
    if (!a || !a->name || !a->rt || a->parked || a->temp || a->depth > 0 || a->aside) return 0;
    if (!a->fname[0] || !a->src || nb_runtime_mem_busy(a->rt)) return 0;
    /* one called a moment ago will be called again: it would only go to
     * the card and come back */
    if ((int32_t)(host_time_now_ms() - a->last_ms) < g_aside_after_s * 1000) return 0;
    char v[16];
    if (header_value(a->src, "unload", v, sizeof v) && !strncmp(v, "no", 2)) return 0;
    (void)sh;
    return 1;
}
static void app_park(shell_t* sh, app_t* a);
static int app_set_aside(shell_t* sh, app_t* a) {
    swap_io io = { sh->card, "", 0, 1 };
    swap_name(sh, a, io.name);
    nb_runtime_mem_trim(a->rt);
    if (nb_runtime_state_save(a->rt, swap_write, &io) != 0) {
        fat_delete(sh->card, SWAP_DIR, io.name);
        a->last_use = 0xFFFFFFFFu;               /* not tried again first */
        if (sh->cfg.log_sink != 2) fprintf(stderr, "[aside] %s: could not be written to the card\n", a->name);
        return -1;
    }
    app_park(sh, a);
    a->aside = 1;
    if (sh->cfg.log_sink != 2) fprintf(stderr, "[aside] %s: its state (%u KB) to the card\n", a->name, (unsigned)(io.at / 1024));
    return 0;
}
/* After app_wake built it again: the state back (0), or -1 (its init
 * runs instead: what it held is lost, and said). */
static int app_back_from_aside(shell_t* sh, app_t* a) {
    swap_io io = { sh->card, "", 0, 0 };
    swap_name(sh, a, io.name);
    int rc = sh->card ? nb_runtime_state_load(a->rt, swap_read, &io) : -1;
    if (rc == -12) {
        /* no memory to hold it now: the file stays, the module parks again */
        if (sh->cfg.log_sink != 2) fprintf(stderr, "[aside] %s: no memory to read its state back yet\n", a->name);
        return -12;
    }
    if (sh->card) fat_delete(sh->card, SWAP_DIR, io.name);
    a->aside = 0;
    if (sh->cfg.log_sink != 2) {
        if (rc == 0) fprintf(stderr, "[aside] %s: back from the card (%u KB)\n", a->name, (unsigned)(io.at / 1024));
        else fprintf(stderr, "[aside] %s: its state could not be read back (%d, at %u); started afresh\n",
                     a->name, rc, (unsigned)io.at);
    }
    return rc;
}
/* The least recently used idle module set aside; 1 if one was. */
static int aside_one(shell_t* sh) {
    if (!g_swap_on || !sh->card) return 0;
    app_t* best = NULL;
    for (int i = 0; i < sh->n_apps; i++) {
        app_t* o = sh->apps[i];
        if (!app_asideable(sh, o) || o->last_use == 0xFFFFFFFFu) continue;
        if (!best || o->last_use < best->last_use) best = o;
    }
    return best && app_set_aside(sh, best) == 0;
}

static int mem_room(size_t add) {
    int free_kb = shell_mem_room_kb(0);
    if (free_kb < 0) return 0;
    int want_kb = (int)((add + 1023) / 1024);
    if (free_kb - want_kb >= g_keep_kb) return 0;
    if (g_room_shell && park_all_idle(g_room_shell, NULL) > 0) {
        free_kb = shell_mem_room_kb(0);
        if (free_kb - want_kb >= g_keep_kb) return 0;
    }
    for (int tries = 0; g_room_shell && tries < 16; tries++) {
        if (!aside_one(g_room_shell)) break;
        free_kb = shell_mem_room_kb(0);
        if (free_kb - want_kb >= g_keep_kb) return 0;
    }
    /* said once per size and free figure, with who holds the most */
    static int said_want, said_free;
    if (want_kb != said_want || free_kb != said_free) {
        said_want = want_kb; said_free = free_kb;
        char who[120] = "";
        app_t* top[3] = { NULL, NULL, NULL };
        for (int i = 0; g_room_shell && i < g_room_shell->n_apps; i++) {
            app_t* o = g_room_shell->apps[i];
            if (!o || !o->name || !o->rt) continue;
            size_t h = nb_runtime_mem_held(o->rt);
            for (int k = 0; k < 3; k++)
                if (!top[k] || h > nb_runtime_mem_held(top[k]->rt)) {
                    for (int j = 2; j > k; j--) top[j] = top[j - 1];
                    top[k] = o;
                    break;
                }
        }
        for (int k = 0; k < 3 && top[k]; k++) {
            size_t l = strlen(who);
            snprintf(who + l, sizeof who - l, "%s%s %u%s", k ? ", " : "", top[k]->name,
                     (unsigned)(nb_runtime_mem_held(top[k]->rt) / 1024), top[k]->depth ? " (in a call)" : "");
        }
        fprintf(stderr, "[mem] no room to grow a module by %d KB (%d KB free; most held: %s KB)\n",
                want_kb, free_kb, who);
    }
    return -1;
}

/* What a module holds but no longer uses goes back (nb_runtime_mem_trim),
 * at a quiet moment only: a window closed, the modules loaded. */
static void mem_trim_log(app_t* a) {
    size_t back = nb_runtime_mem_trim(a->rt);
    if (back >= 16384 && g_room_shell && g_room_shell->cfg.log_sink != 2)
        fprintf(stderr, "[mem] %s gave back %u KB\n", a->name, (unsigned)(back / 1024));
}

/* Loading from the card: every .NB file in the module folder. */
typedef struct { shell_t* sh; int loaded; int quiet; const char* dir; int pass; } card_scan;

/* THE MODULES NOT LOADED (2026-12-03: on the watch with a full card 130
 * files "did not load" and nothing said so on the screen). Each file of
 * the card that did not become a module is kept here with the reason,
 * for the person: host_load_failed(i, out, max) gives line i, "NAME
 * (FILE): why", its length, -1 past the last; host_load_failed(-1, 0, 0)
 * the count (sysinfo's "not loaded" row, the SD inspector's list). A
 * file loaded later (rescan) leaves the list. */
#define NL_MAX 64
static struct { char file[13]; char name[32]; char why[96]; } g_nl[NL_MAX];
static int g_nl_n;          /* how many, even past NL_MAX */

static void not_loaded(const char* fname, const char* name, const char* why) {
    for (int i = 0; i < g_nl_n && i < NL_MAX; i++)
        if (!strcmp(g_nl[i].file, fname)) { snprintf(g_nl[i].why, sizeof g_nl[i].why, "%s", why); return; }
    if (g_nl_n < NL_MAX) {
        snprintf(g_nl[g_nl_n].file, sizeof g_nl[0].file, "%s", fname);
        snprintf(g_nl[g_nl_n].name, sizeof g_nl[0].name, "%s", name ? name : "");
        snprintf(g_nl[g_nl_n].why, sizeof g_nl[0].why, "%s", why);
    }
    g_nl_n++;
}
static void loaded_now(const char* fname) {
    int n = g_nl_n < NL_MAX ? g_nl_n : NL_MAX;
    for (int i = 0; i < n; i++)
        if (!strcmp(g_nl[i].file, fname)) {
            memmove(&g_nl[i], &g_nl[i + 1], (size_t)(n - i - 1) * sizeof g_nl[0]);
            g_nl_n--;
            return;
        }
}
int shell_not_loaded_count(void) { return g_nl_n; }
/* Line i of that list, "NAME (FILE): why", for the C side (the boot
 * screen when the desktop is missing). -1 past the last. */
int shell_not_loaded_line(int i, char* out, int max) {
    if (i < 0 || i >= g_nl_n || i >= NL_MAX || max < 1) return -1;
    if (g_nl[i].name[0])
        return snprintf(out, (size_t)max, "%s (%s): %s", g_nl[i].name, g_nl[i].file, g_nl[i].why);
    return snprintf(out, (size_t)max, "%s: %s", g_nl[i].file, g_nl[i].why);
}

/* THE DEVICE'S OWN SET FIRST (2026-12-03: the Pi's whole MODULES on the
 * watch's card; the Pi's services filled the memory before the watch's
 * taskbar and winedit could load). A port that ships its own modules on
 * a volume of its own (the watch's flash) names them here; a card then
 * loads those first, the rest after while there is room. Without it
 * the services and libraries go first. */
static char* g_first;
static int first_cb(void* user, const char* fname, uint32_t size) {
    fat_fs* v = (fat_fs*)user;
    size_t fl = strlen(fname);
    if (fl < 4 || strcmp(fname + fl - 3, ".NB") != 0 || !size) return 0;
    char top[1025], nm[64];
    uint32_t got = 0;
    if (fat_read_at(v, CARD_DIR, fname, 0, (uint8_t*)top, sizeof top - 1, &got, NULL) != 0) return 0;
    top[got] = 0;
    if (source_module_name(top, nm, sizeof nm) != 0) return 0;
    size_t have = g_first ? strlen(g_first) : 0;
    char* n = realloc(g_first, have + strlen(nm) + 3);
    if (!n) return 1;
    if (!have) { n[0] = ' '; n[1] = 0; have = 1; }
    g_first = n;
    snprintf(g_first + have, strlen(nm) + 2, "%s ", nm);
    return 0;
}
int shell_first_from(shell_t* sh, void* fat_volume) {
    (void)sh;
    free(g_first);
    g_first = NULL;
    if (fat_volume) fat_list((fat_fs*)fat_volume, CARD_DIR, first_cb, fat_volume);
    int n = 0;
    for (const char* p = g_first; p && *p; p++) if (*p == ' ' && p[1]) n++;
    return n;
}

#define FILE_LARGEST (16u * 1024 * 1024)   /* biggest module file read */

/* ─── The load table (2026-12-07, the person: "Its just a list, a text
 * list ... not load anything till clicked. A load table with all
 * modules"; "Shouldn't be more than 300kb") ─────────────────────────
 * MODULES/INDEX.TXT holds, for every module that waits unbuilt until
 * its first call (lazy), what the shell keeps of it until then: its
 * header's key lines, its exported functions, the footer values that
 * differ from cas10.nb's defaults and its `changed:` line. An entry:
 *   == FNAME SIZE
 *   // name: ...           (header keys)
 *   export func f ->       (functions; a "param p" line each parameter)
 *   // cas10: 1            (footer)
 * At boot a module whose file has the size its entry says is registered
 * from the entry: its file is not opened until it is used (then read
 * whole, as a parked module's is). When the shell writes a module's file
 * its entry is marked "!= " in place (one byte); a file of another size
 * (copied from a computer) or not in the table is read whole. After the
 * boot the table is written again if anything was read whole or is
 * gone. An update from a zip deletes it. All 216 modules: ~200 KB. */
static char* g_idx;              /* the table read at boot, "\n" first */
static int g_idx_n, g_idx_used, g_idx_dirty;

static void idx_read(fat_fs* card) {
    uint32_t size = 0, got = 0;
    char probe[1];
    free(g_idx); g_idx = NULL;
    g_idx_n = g_idx_used = 0;
    g_idx_dirty = 0;
    if (fat_read_at(card, CARD_DIR, INDEX_FILE, 0, (uint8_t*)probe, 0, &got, &size) != 0 || !size) {
        g_idx_dirty = 1;
        return;
    }
    g_idx = malloc((size_t)size + 2);
    if (!g_idx) return;
    g_idx[0] = '\n';
    if (fat_read_at(card, CARD_DIR, INDEX_FILE, 0, (uint8_t*)g_idx + 1, size, &got, NULL) != 0) got = 0;
    g_idx[got + 1] = 0;
    for (const char* q = g_idx; (q = strstr(q, "\n== ")) != NULL; q++) g_idx_n++;
    for (const char* q = g_idx; (q = strstr(q, "\n!= ")) != NULL; q++) g_idx_dirty = 1;
}
/* The entry for a file of this size: its text (after the == line) and
 * length, and where its line starts in the table (+1); NULL if none. */
static const char* idx_find(const char* fname, uint32_t size, size_t* len, uint32_t* off) {
    char pat[48];
    if (!g_idx) return NULL;
    snprintf(pat, sizeof pat, "\n== %s %u\n", fname, (unsigned)size);
    const char* e = strstr(g_idx, pat);
    if (!e) return NULL;
    const char* t = e + strlen(pat);
    const char* end = t;
    while ((end = strchr(end, '\n')) != NULL && end[1] && !((end[1] == '=' || end[1] == '!') && end[2] == '=' && end[3] == ' '))
        end++;
    if (!end) end = t + strlen(t);
    else end++;
    if (len) *len = (size_t)(end - t);
    if (off) *off = (uint32_t)(e - g_idx);      /* e+1 is the '=', minus the "\n" put first */
    return t;
}
/* The shell is about to write the module's file: its entry no longer
 * says what the file holds. */
static void idx_stale(shell_t* sh, app_t* a) {
    if (!a->idx_off || !sh->card) return;
    fat_write_at(sh->card, CARD_DIR, INDEX_FILE, a->idx_off - 1, (const uint8_t*)"!", 1);
    a->idx_off = 0;
}
/* A module registered from its entry: what it keeps is the header; its
 * blocks are named (footer `data`) and read from the file when asked. */
static void idx_cut(app_t* a, uint32_t off, int in_table) {
    size_t h = header_length(a->src);
    a->src[h] = 0;
    a->src_cut = 1;
    const char* dl = cas10_get(a, "data");
    char w[24];
    for (const char* p = dl ? dl : ""; next_word(&p, w, sizeof w); ) data_find(a, w, 1);
    if (a->n_blk) a->blk_cut = 1;
    a->idx_off = in_table ? off + 1 : 0;
}
/* After the boot: the table again from what the shell holds, if it
 * changed. */
static void idx_write(shell_t* sh) {
    size_t cap = 0, n = 0;
    char* out = NULL;
    if (!sh->card || !sh->cfg.park) goto done;
    if (sh->cfg.log_sink != 2)
        printf("[index] %d entries, %d used%s\n", g_idx_n, g_idx_used, g_idx_dirty ? ", some files read whole" : "");
    if (!g_idx_dirty && g_idx_used == g_idx_n) goto done;
    /* cas10.nb's defaults ("key: value" lines): a footer value equal to
     * its default is not written (the module receives it again) */
    char* dfl = NULL;
    {
        app_t* c = find_app_by_name(sh, "cas10");
        int b = c ? data_find(c, "defaults", 0) : -1;
        if (b >= 0 && !c->blk[b].lazy && c->blk[b].text) {
            dfl = malloc((size_t)c->blk[b].len + 3);
            if (dfl) { dfl[0] = '\n'; memcpy(dfl + 1, c->blk[b].text, (size_t)c->blk[b].len);
                       dfl[c->blk[b].len + 1] = '\n'; dfl[c->blk[b].len + 2] = 0; }
        }
    }
    for (int i = 0; i < sh->n_apps; i++) {
        app_t* a = sh->apps[i];
        if (!a->name || !a->idx_ex || !a->fname[0] || strcmp(app_dir(a), CARD_DIR) || !a->src) continue;
        size_t need = n + strlen(a->src) + strlen(a->idx_ex) + (size_t)a->n_c10 * (CAS10_VAL + 32) + CHG_MAX + 128;
        if (need > cap) {
            size_t nc = need * 2 > 65536 ? need * 2 : 65536;
            char* g = realloc(out, nc);
            if (!g) { free(dfl); goto done; }
            out = g; cap = nc;
        }
        a->idx_off = (uint32_t)n + 1;
        n += (size_t)sprintf(out + n, "== %s %u\n", a->fname, (unsigned)a->idx_size);
        /* the header's key lines ("// key: value"), not its prose */
        size_t h = header_length(a->src);
        for (const char* p = a->src; p < a->src + h; ) {
            const char* e = memchr(p, '\n', (size_t)(a->src + h - p));
            size_t l = e ? (size_t)(e - p) : (size_t)(a->src + h - p);
            if (!strncmp(p, "// cas10:", 9)) break;          /* a file of comments only: its footer follows */
            const char* k = p + 2;
            while (k < p + l && *k == ' ') k++;
            const char* c = k;
            while (c < p + l && ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') ||
                                 (*c >= '0' && *c <= '9') || *c == '_' || *c == '.' || *c == '-')) c++;
            if (l >= 2 && p[0] == '/' && p[1] == '/' && c > k && c < p + l && *c == ':') {
                memcpy(out + n, p, l); n += l; out[n++] = '\n';
            }
            p += l + 1;
        }
        n += (size_t)sprintf(out + n, "%s// cas10: 1\n", a->idx_ex);
        for (int j = 0; j < a->n_c10; j++) {
            int s = shared_find(a->c10[j].key);
            if (a->c10[j].dflt || (s >= 0 && !strcmp(g_shared[s].val, a->c10[j].val))) continue;
            if (dfl) {
                char pat[CAS10_VAL + 32];
                snprintf(pat, sizeof pat, "\n%s: %s\n", a->c10[j].key, a->c10[j].val);
                if (strstr(dfl, pat)) continue;
            }
            n += (size_t)sprintf(out + n, "// %s: %s\n", a->c10[j].key, a->c10[j].val);
        }
        if (!a->chg_legacy || a->chg[0])
            n += (size_t)sprintf(out + n, "// changed: %s%s%s\n", a->chg_legacy ? "*" : "",
                                 a->chg_legacy && a->chg[0] ? " " : "", a->chg);
    }
    free(dfl);
    if (n && fat_write(sh->card, CARD_DIR, INDEX_FILE, (const uint8_t*)out, (uint32_t)n) == 0) {
        if (sh->cfg.log_sink != 2) printf("[index] the load table written: %u KB\n", (unsigned)(n / 1024));
    } else {
        for (int i = 0; i < sh->n_apps; i++) sh->apps[i]->idx_off = 0;
    }
done:
    free(out);
    for (int i = 0; i < sh->n_apps; i++) { free(sh->apps[i]->idx_ex); sh->apps[i]->idx_ex = NULL; }
    free(g_idx); g_idx = NULL;
}
/* An entry made from a file not in the table, read 32 KB at a time
 * (a module of 8 MB never held whole): its header's key lines, its
 * exported functions (as export_scan reads them), its last footer. */
static char* idx_scan_file(fat_fs* card, const char* fname, uint32_t size) {
    enum { PIECE = 32768, LINE = 4096 };
    char* buf = malloc(PIECE);
    char* line = malloc(LINE + 1);
    size_t cap = 8192, n = 0, fcap = 4096, fn = 0;
    char* out = malloc(cap);
    char* foot = malloc(fcap);
    int in_head = 1, cur_exp = 0, in_foot = 0, ll = 0, ok = buf && line && out && foot;
    for (uint32_t off = 0; ok && off < size; ) {
        uint32_t got = 0, want = size - off > PIECE ? PIECE : size - off;
        if (fat_read_at(card, CARD_DIR, fname, off, (uint8_t*)buf, want, &got, NULL) != 0 || !got) { ok = 0; break; }
        off += got;
        for (uint32_t i = 0; i <= got; i++) {
            int end = i == got ? (off >= size) : buf[i] == '\n';
            if (i < got && !end) { if (ll < LINE) line[ll++] = buf[i]; continue; }
            if (i == got && !end) break;
            line[ll] = 0;
            while (ll && line[ll - 1] == '\r') line[--ll] = 0;
            const char* q = line;
            while (*q == ' ' || *q == '\t') q++;
            int comment = q[0] == '/' && q[1] == '/';
            /* what goes where; a line kept is copied with its newline */
            const char* keep = NULL;
            char made[200];
            if (!strncmp(q, "// cas10:", 9)) { in_foot = 1; in_head = 0; fn = 0; }
            if (in_foot && comment) {
                if (fn + (size_t)ll + 2 > fcap) {
                    char* g = realloc(foot, fcap = (fn + (size_t)ll + 2) * 2);
                    if (!g) { ok = 0; break; }
                    foot = g;
                }
                memcpy(foot + fn, line, (size_t)ll); fn += (size_t)ll; foot[fn++] = '\n';
            } else if (in_head && (comment || !*q)) {
                const char* k = q + 2;
                while (*k == ' ') k++;
                const char* c = k;
                while ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') ||
                       *c == '_' || *c == '.' || *c == '-') c++;
                if (comment && c > k && *c == ':') keep = line;
            } else {
                if (!comment && *q) { in_head = 0; in_foot = 0; }
                const char* t[4]; int tl[4];
                int nt = es_tokens(line, line + ll, t, tl, 4);
                int is_string = nt >= 1 && es_is(t[0], tl[0], "string");
                int exp = nt >= 2 && es_is(t[0], tl[0], "export") && es_is(t[1], tl[1], "func");
                if (!is_string && nt >= 1 && (exp || es_is(t[0], tl[0], "func"))) {
                    cur_exp = exp && nt > 2;
                    if (cur_exp) {
                        snprintf(made, sizeof made, "export func %.*s%s", tl[2] < 150 ? tl[2] : 150, t[2],
                                 nt > 3 && es_is(t[3], tl[3], "->") ? " ->" : "");
                        keep = made;
                    }
                } else if (!is_string && cur_exp && nt >= 2 && es_is(t[0], tl[0], "param")) {
                    keep = "param p";
                }
            }
            if (keep) {
                size_t kl = strlen(keep);
                if (n + kl + 2 > cap) {
                    char* g = realloc(out, cap = (n + kl + 2) * 2);
                    if (!g) { ok = 0; break; }
                    out = g;
                }
                memcpy(out + n, keep, kl); n += kl; out[n++] = '\n';
            }
            ll = 0;
        }
    }
    free(buf); free(line);
    if (ok && n + fn + 1 > cap) { char* g = realloc(out, n + fn + 1); if (g) out = g; else ok = 0; }
    if (!ok) { free(out); free(foot); return NULL; }
    memcpy(out + n, foot, fn); n += fn; out[n] = 0;
    free(foot);
    return out;
}

/* A file's top from its entry, if the table has it (no card read). */
static int idx_top(const char* fname, uint32_t size, char* top, size_t max) {
    size_t l;
    const char* t = idx_find(fname, size, &l, NULL);
    if (!t) return -1;
    if (l > max - 1) l = max - 1;
    memcpy(top, t, l); top[l] = 0;
    return 0;
}

static int card_load_one(void* user, const char* fname, uint32_t size) {
    static char small[FILE_MAX];
    card_scan* cs = (card_scan*)user;
    size_t fl = strlen(fname);
    if (fl < 4 || strcmp(fname + fl - 3, ".NB") != 0) return 0;
    if (size == 0) return 0;
    /* THE SYSTEM'S PARTS FIRST (2026-12-03: with a full card the watch
     * ran out of memory and the last files, winedit among them, did not
     * load, so no window could be drawn): pass 1 loads the services and
     * libraries (what the desktop and the apps call) and anything that
     * says unload: no; pass 2 the rest. A pass reads only the file's top
     * to decide. */
    if (cs->pass) {
        char top[1025], v[24];
        uint32_t got = 0;
        int core = 0;
        if ((!cs->dir && idx_top(fname, size, top, sizeof top) == 0) ||
            fat_read_at(cs->sh->card, cs->dir ? cs->dir : CARD_DIR, fname, 0,
                        (uint8_t*)top, sizeof top - 1, &got, NULL) == 0) {
            if (got) top[got] = 0;
            if (g_first) {
                /* the device's own set first (shell_first_from) */
                char nm[64], key[68];
                if (source_module_name(top, nm, sizeof nm) == 0) {
                    snprintf(key, sizeof key, " %s ", nm);
                    if (strstr(g_first, key)) core = 1;
                }
            } else if (header_value(top, "category", v, sizeof v) &&
                (!strcmp(v, "service") || !strcmp(v, "library"))) core = 1;
            if (header_value(top, "unload", v, sizeof v) && !strncmp(v, "no", 2)) core = 1;
        }
        if (core != (cs->pass == 1)) return 0;
    }
    /* loaded already from this very file (the first group, by name) */
    for (int i = 0; i < cs->sh->n_apps; i++)
        if (cs->sh->apps[i] && cs->sh->apps[i]->name && !strcmp(cs->sh->apps[i]->fname, fname) &&
            cs->sh->apps[i]->dir && !strcmp(cs->sh->apps[i]->dir, cs->dir ? cs->dir : CARD_DIR))
            return 0;
    if (size >= FILE_LARGEST) {
        not_loaded(fname, NULL, "larger than 16 MB");
        return 0;
    }
    /* Most modules fit the fixed buffer; a large one (a converted program,
     * a picture) is read a piece at a time, its large blocks left in the
     * file (card_read_lean), into a buffer of its own. */
    const char* dir = cs->dir ? cs->dir : CARD_DIR;
    int foreign = !strcmp(dir, FOREIGN_DIR);
    uint32_t len = 0;
    char* text;
    /* in the load table: registered from its entry, the file not opened */
    const char* ie = NULL;
    size_t il = 0;
    uint32_t ioff = 0;
    int from_idx = 0;
    if (!foreign && !g_loading_first && cs->sh->cfg.park && (ie = idx_find(fname, size, &il, &ioff)) != NULL) {
        char* t = malloc(il + 1);
        if (t) {
            memcpy(t, ie, il); t[il] = 0;
            if (lazy_wanted(cs->sh, t)) { text = t; len = (uint32_t)il; from_idx = 1; }
            else free(t);
        }
    }
    /* not in the table: its entry made from the file a piece at a time;
     * a module that waits for its first call is registered from it */
    if (!from_idx && !foreign && !g_loading_first && cs->sh->cfg.park) {
        char* t = idx_scan_file(cs->sh->card, fname, size);
        if (t && lazy_wanted(cs->sh, t)) { text = t; len = (uint32_t)strlen(t); from_idx = 2; ioff = 0; }
        else free(t);
    }
    if (from_idx == 1) {
        g_idx_used++;
    } else if (from_idx) {
        g_idx_dirty = 1;
    } else if (size < sizeof(small)) {
        text = small;
        if (fat_read(cs->sh->card, dir, fname, (uint8_t*)text, (uint32_t)sizeof(small) - 1, &len) != 0) {
            not_loaded(fname, NULL, "the card could not read it");
            return 0;
        }
        text[len] = 0;
    } else {
        text = card_read_lean(cs->sh->card, dir, fname, size, &len);
        if (!text) {
            char why[64];
            snprintf(why, sizeof why, "no memory to read its %u KB", (unsigned)((size + 1023) / 1024));
            fprintf(stderr, "shell: %s: %s\n", fname, why);
            not_loaded(fname, NULL, why);
            return 0;
        }
        if (len + 4096 < size)
            printf("[load] %s: %u KB read, %u KB left in the file\n", fname,
                   (unsigned)((len + 1023) / 1024), (unsigned)((size - len) / 1024));
    }
    /* Room first (2026-12-03, the watch with the Pi's whole card: the
     * parser ran out of memory in the middle of a file and the watch
     * restarted, again and again). Reading, parsing and building a module
     * takes several times its text for a moment; where the port says how
     * much is free, a file that would not fit beside what the system
     * needs is left on the card, and said. Counted on what was read: a
     * picture's large blocks stay in the file (card_read_lean). 1 MB stays free beside it:
     * what loads must also be able to run (an app's pages when it wakes,
     * a window, the radio). */
    {
        int free_kb = shell_mem_room_kb(0), block_kb = shell_mem_room_kb(1);
        int need_kb = (int)(len / 1024) * 6 + 1024, blk_kb = (int)(len / 1024) * 2 + 64;
        /* super lazy (2026-12-07, the person: "all modules can be on the
         * watch and they just will never load"): a module that will wait
         * for its first call is only scanned and kept as its header, so it
         * takes its text twice for a moment, not a build; the build's
         * room is asked when it wakes (app_wake_try) */
        if (cs->sh->cfg.park && !g_loading_first && text_lazy(text)) {
            need_kb = (int)(len / 1024) * 2 + 128;
            blk_kb = (int)(len / 1024) + 16;
        }
        if (free_kb >= 0 && (free_kb < need_kb || block_kb < blk_kb)) {
            char why[96];
            snprintf(why, sizeof why, "no room: about %d KB needed to load it, %d KB free",
                     need_kb, free_kb);
            fprintf(stderr, "shell: %s: %s\n", fname, why);
            not_loaded(fname, NULL, why);
            if (text != small) free(text);
            return 0;
        }
    }
    char name[64];
    if (source_module_name(text, name, sizeof(name)) != 0) {
        fprintf(stderr, "shell: %s has no // name: header; skipped\n", fname);
        not_loaded(fname, NULL, "no // name: line at its top");
        if (text != small) free(text);
        return 0;
    }
    if (find_app_by_name(cs->sh, name)) {
        /* a file from elsewhere never takes over a name already loaded:
         * the system's modules are loaded first */
        app_t* o = find_app_by_name(cs->sh, name);
        if (!cs->quiet || foreign)
            fprintf(stderr, "shell: %s/%s: module %s is already loaded; skipped\n", dir, fname, name);
        /* another file with the same name (a copy): said; the module's
         * own file again (a rescan) is not */
        if (strcmp(o->fname, fname) != 0 || strcmp(app_dir(o), dir) != 0) {
            char why[64];
            if (o->fname[0]) snprintf(why, sizeof why, "same name as %s/%s, which is loaded", app_dir(o), o->fname);
            else snprintf(why, sizeof why, "a module of that name is loaded already");
            not_loaded(fname, name, why);
        }
        if (text != small) free(text);
        return 0;
    }
    g_lazy_ok = 1;
    g_load_foreign = foreign;
    int lrc = shell_load_nb_source(cs->sh, name, text);
    g_load_foreign = 0;
    g_lazy_ok = 0;
    if (lrc == 0) {
        app_t* a = find_app_by_name(cs->sh, name);
        if (a) {
            snprintf(a->fname, sizeof(a->fname), "%s", fname);
            a->dir = foreign ? FOREIGN_DIR : CARD_DIR;
            a->idx_size = size;
            if (from_idx) idx_cut(a, ioff, from_idx == 1);
            else if (a->idx_ex) g_idx_dirty = 1;     /* read whole: the table is written again */
            /* parked as it loaded: now that its file is known, only the
             * header stays in RAM */
            if (a->parked) app_src_cut(cs->sh, a);
        }
        /* from elsewhere: it was given a domain of its own as it registered,
         * before any of its code could run (its init comes later) */
        if (foreign)
            printf("[domain] %s/%s (%s): domain %08x\n", dir, fname, name,
                   (unsigned)kernel_domain(cs->sh->k, name));
        cs->loaded++;
        loaded_now(fname);
    } else {
        fprintf(stderr, "shell: %s (%s) did not load: %s\n", fname, name, g_load_why);
        not_loaded(fname, name, g_load_why[0] ? g_load_why : "no memory");
    }
    if (text != small) free(text);
    boot_tick();
    return 0;
}

/* Load any module files that have appeared in the card's folder since
 * boot, and initialise them. Returns how many were loaded. */
int shell_rescan_card(shell_t* sh) {
    card_scan cs = { sh, 0, 0, NULL, 0 };
    if (!sh->card) return 0;
    cs.quiet = 1;
    cs.dir = CARD_DIR;
    fat_list(sh->card, CARD_DIR, card_load_one, &cs);
    cs.dir = FOREIGN_DIR;
    fat_list(sh->card, FOREIGN_DIR, card_load_one, &cs);
    if (cs.loaded) shell_init_modules(sh);
    return cs.loaded;
}

/* ─── Updates: the card's UPDATE folder ──────────────────────────────
 * A release carries its module files in UPDATE, never in MODULES, so
 * copying it onto a card overwrites nothing of the user's. At boot,
 * before any module loads, each file in UPDATE goes into MODULES once:
 *
 *   - no file in MODULES has its module (by `// name:`): it is written
 *     there as it is (with an empty `changed:` line): "[update] x: new";
 *   - else the two are merged into the old file: code, header and the
 *     order of the footer from the update; each footer key and data
 *     block the old file lists in `changed:` keeps the old value, all
 *     others take the update's; a key or block only in the old file is
 *     kept if listed, dropped if not. A listed block whose old and new
 *     texts are both "key: value" lines keeps its lines and gains the
 *     update's new keys. A legacy file (no `changed:` line, or `*` in
 *     it) counts as changed everywhere: every key and block it has is
 *     kept, and only what it lacks arrives; the merged file lists what
 *     was kept that differs from the update, so it is kept next time.
 *
 * Then the file is deleted from UPDATE, so each update is applied once. */
#define UPDATE_DIR "UPDATE"

typedef struct { char fname[13]; uint32_t size; char name[64]; } card_file;
typedef struct { card_file* f; int n, cap; } card_files;

static int card_files_cb(void* user, const char* fname, uint32_t size) {
    card_files* l = (card_files*)user;
    size_t fl = strlen(fname);
    if (fl < 4 || strcmp(fname + fl - 3, ".NB") != 0) return 0;
    if (l->n == l->cap) {
        int nc = l->cap ? l->cap * 2 : 64;
        card_file* nf = realloc(l->f, (size_t)nc * sizeof(card_file));
        if (!nf) return 1;
        l->f = nf; l->cap = nc;
    }
    card_file* c = &l->f[l->n++];
    snprintf(c->fname, sizeof c->fname, "%s", fname);
    c->size = size;
    c->name[0] = 0;
    return 0;
}

static char* card_read_alloc(fat_fs* card, const char* dir, const char* fname, uint32_t size) {
    if (size == 0 || size >= FILE_LARGEST) return NULL;
    char* t = malloc(size + 1);
    uint32_t len = 0;
    if (!t) return NULL;
    if (fat_read(card, dir, fname, (uint8_t*)t, size, &len) != 0) { free(t); return NULL; }
    t[len] = 0;
    return t;
}

static app_t* parse_module_file(const char* text) {
    app_t* a = calloc(1, sizeof(app_t));
    if (!a) return NULL;
    a->src = strdup(text);
    if (!a->src) { free(a); return NULL; }
    cas10_parse(a, text);
    data_load(a, text);
    return a;
}

static void free_module_file(app_t* a) {
    if (!a) return;
    free(a->src);
    c10_free(a);
    for (int i = 0; i < a->n_blk; i++) free(a->blk[i].text);
    free(a);
}

/* 1 if every line of t is "key: value" (a key of letters, digits, _). */
static int kv_text(const char* t) {
    if (!t || !*t) return 0;
    for (const char* p = t; *p; ) {
        const char* k = p;
        while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
               (*p >= '0' && *p <= '9') || *p == '_') p++;
        if (p == k || *p != ':') return 0;
        while (*p && *p != '\n') p++;
        if (*p) p++;
    }
    return 1;
}
static int kv_has(const char* t, const char* key, size_t kl) {
    for (const char* p = t; *p; ) {
        if (!strncmp(p, key, kl) && p[kl] == ':') return 1;
        while (*p && *p != '\n') p++;
        if (*p) p++;
    }
    return 0;
}
/* old's lines, then the update's lines whose keys old lacks. */
static char* kv_merge(const char* old, const char* upd) {
    size_t n = strlen(old);
    char* out = malloc(n + strlen(upd) + 2);
    if (!out) return NULL;
    memcpy(out, old, n + 1);
    for (const char* p = upd; *p; ) {
        const char* e = strchr(p, '\n');
        size_t ll = e ? (size_t)(e - p) : strlen(p);
        size_t kl = (size_t)(strchr(p, ':') - p);
        if (!kv_has(old, p, kl)) {
            out[n++] = '\n';
            memcpy(out + n, p, ll); n += ll;
            out[n] = 0;
        }
        p += ll;
        if (*p) p++;
    }
    return out;
}

static void kept_add(char* kept, size_t max, const char* tok) {
    size_t n = strlen(kept);
    if (n + strlen(tok) + 2 >= max) return;
    if (n) kept[n++] = ' ';
    strcpy(kept + n, tok);
}

/* Compose a module's file into a buffer of its own. */
static char* compose_alloc(const app_t* a, int* len) {
    size_t need = strlen(a->src) + CAS10_MAX * (CAS10_VAL + 48) + CHG_MAX + 384;
    for (int k = 0; k < a->n_blk; k++) need += (size_t)a->blk[k].len * 2 + 128;
    char* out = malloc(need);
    if (!out) return NULL;
    *len = compose_file(a, out, need - 1);
    if (*len < 0) { free(out); return NULL; }
    out[*len] = 0;
    return out;
}

/* The file that results from update text upd over the card's file old
 * (NULL: no old file). Returns it (malloc'd) and its length; `kept`
 * gets what kept the card's value although the update's differs. */
static char* merge_update(const char* old, const char* upd, int* len, char* kept, size_t kmax) {
    app_t* o = old ? parse_module_file(old) : NULL;
    app_t* u = parse_module_file(upd);
    app_t* m = calloc(1, sizeof(app_t));
    char* out = NULL;
    kept[0] = 0;
    if ((old && !o) || !u || !m) goto done;
    int legacy = o && o->chg_legacy;
    m->src = u->src;
    /* the footer, in the update's order */
    for (int i = 0; i < u->n_c10 && m->n_c10 < CAS10_MAX; i++) {
        const char* k = u->c10[i].key;
        const char* uv = u->c10[i].val;
        const char* ov = o ? cas10_get(o, k) : NULL;
        int mine = ov && strcmp(k, "data") && (legacy || chg_has(o, k));
        const char* mv = mine ? ov : uv;
        c10_put(m, m->n_c10, k, strlen(k), mv, strlen(mv));
        if (!mine) continue;
        int differs = strcmp(ov, uv) != 0;
        if (!legacy || differs) chg_add(m, k);
        if (differs) kept_add(kept, kmax, k);
    }
    /* keys only in the old file */
    for (int i = 0; o && i < o->n_c10 && m->n_c10 < CAS10_MAX; i++) {
        const char* k = o->c10[i].key;
        if (cas10_get(u, k) || !strcmp(k, "data") || !(legacy || chg_has(o, k))) continue;
        c10_put(m, m->n_c10, k, strlen(k), o->c10[i].val, strlen(o->c10[i].val));
        chg_add(m, k);
        kept_add(kept, kmax, k);
    }
    /* data blocks: the update's, then the old file's own */
    for (int pass = 0; pass < 2; pass++) {
        app_t* from = pass ? o : u;
        for (int b = 0; from && b < from->n_blk && m->n_blk < DATA_MAX; b++) {
            const char* nm = from->blk[b].name;
            char tok[32];
            snprintf(tok, sizeof tok, "block:%s", nm);
            if (nm[0] == '~') continue;
            if (pass && data_find(u, nm, 0) >= 0) continue;
            int ob = o ? data_find(o, nm, 0) : -1;
            int mine = ob >= 0 && (legacy || chg_has(o, tok));
            if (pass && !mine) continue;
            const char* ut = pass ? "" : (u->blk[b].text ? u->blk[b].text : "");
            const char* ot = ob >= 0 && o->blk[ob].text ? o->blk[ob].text : "";
            char* merged = NULL;
            const char* t = ut;
            if (mine) {
                t = ot;
                if (!pass && kv_text(ot) && kv_text(ut) && (merged = kv_merge(ot, ut)) != NULL) t = merged;
            }
            int i = data_find(m, nm, 1);
            if (i >= 0) data_set(m, i, t, (int)strlen(t));
            free(merged);
            if (!mine) continue;
            int differs = pass || strcmp(ot, ut) != 0;
            if (!legacy || differs) chg_add(m, tok);
            if (differs) kept_add(kept, kmax, tok);
        }
    }
    /* `data` names the blocks the file now has */
    {
        char list[CAS10_VAL] = "";
        for (int b = 0; b < m->n_blk; b++) {
            if (strlen(list) + strlen(m->blk[b].name) + 2 >= sizeof list) break;
            if (list[0]) strcat(list, " ");
            strcat(list, m->blk[b].name);
        }
        int i;
        for (i = 0; i < m->n_c10; i++) if (!strcmp(m->c10[i].key, "data")) break;
        if (i < m->n_c10 || list[0]) c10_put(m, i, "data", 4, list, strlen(list));
    }
    m->chg_legacy = 0;
    out = compose_alloc(m, len);
done:
    if (m) {
        c10_free(m);
        for (int i = 0; i < m->n_blk; i++) free(m->blk[i].text);
        free(m);
    }
    free_module_file(o);
    free_module_file(u);
    return out;
}

/* A free 8.3 name in MODULES for a new module's file: the update's own
 * short name unless it is a long name's alias (NAME~1.NB), else one made
 * from the module's name as the shell makes it (pick_fname). */
static void update_fname(fat_fs* card, const card_files* mods, const char* upname,
                         const char* modname, char out[13]) {
    char base[9];
    int o = 0;
    for (const char* p = modname; *p && o < 8; p++) {
        char c = *p;
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) c = '_';
        base[o++] = c;
    }
    base[o] = 0;
    for (int tries = 0; tries < 101; tries++) {
        if (tries == 0) {
            if (strchr(upname, '~')) continue;
            snprintf(out, 13, "%s", upname);
        } else if (tries == 1) {
            snprintf(out, 13, "%s.NB", base);
        } else {
            base[o > 5 ? 5 : o] = 0;
            snprintf(out, 13, "%s~%d.NB", base, tries - 1);
        }
        int taken = fat_exists(card, CARD_DIR, out);
        for (int j = 0; j < mods->n && !taken; j++) taken = !strcmp(mods->f[j].fname, out);
        if (!taken) return;
    }
    out[0] = 0;
}

/* The first thing the update could not do, for the screen when the
 * desktop is missing (shell_update_note). */
static char g_update_note[120];
int shell_update_note(char* out, int max) {
    return g_update_note[0] ? snprintf(out, (size_t)max, "%s", g_update_note) : 0;
}
#define UPDATE_NOTE(...) do { if (!g_update_note[0]) \
    snprintf(g_update_note, sizeof g_update_note, __VA_ARGS__); } while (0)

/* A new module from UPDATE copied into MODULES 32 KB at a time, then
 * taken out of UPDATE. 1 done; 0 not (its half copy removed). */
static int card_copy_new(fat_fs* card, const card_file* uf, card_files* mods, const char* name) {
    char fname[13];
    update_fname(card, mods, uf->fname, name, fname);
    uint8_t* buf = malloc(32768);
    if (!fname[0] || !buf) { free(buf); return 0; }
    int ok = fat_write(card, CARD_DIR, fname, buf, 0) == 0;
    for (uint32_t off = 0; ok && off < uf->size; ) {
        uint32_t got = 0, want = uf->size - off > 32768 ? 32768 : uf->size - off;
        ok = fat_read_at(card, UPDATE_DIR, uf->fname, off, buf, want, &got, NULL) == 0 && got == want &&
             fat_append(card, CARD_DIR, fname, buf, got) == 0;
        off += got;
    }
    free(buf);
    if (!ok) {
        fat_delete(card, CARD_DIR, fname);
        printf("[update] %s: could not copy it a piece at a time; left in UPDATE\n", name);
        return 0;
    }
    printf("[update] %s: new (%u KB, copied in pieces)\n", name, (unsigned)(uf->size / 1024));
    int had = mods->n;
    card_files_cb(mods, fname, uf->size);
    if (mods->n > had) snprintf(mods->f[had].name, sizeof mods->f[had].name, "%s", name);
    if (fat_delete(card, UPDATE_DIR, uf->fname) != 0)
        printf("[update] %s: could not delete UPDATE/%s\n", name, uf->fname);
    return 1;
}

/* Apply every file in UPDATE to MODULES (see above). */
static void card_apply_updates(fat_fs* card) {
    card_files up = {0}, mods = {0};
    if (fat_list(card, UPDATE_DIR, card_files_cb, &up) != 0 || up.n == 0) { free(up.f); return; }
    printf("[update] %d module file%s in UPDATE\n", up.n, up.n == 1 ? "" : "s");
    fat_list(card, CARD_DIR, card_files_cb, &mods);
    /* each file's name from its top (a module of 8 MB is not read for it) */
    char* top = malloc(4097);
    for (int i = 0; i < mods.n; i++) {
        uint32_t got = 0;
        mods.f[i].name[0] = 0;
        if (top && fat_read_at(card, CARD_DIR, mods.f[i].fname, 0, (uint8_t*)top, 4096, &got, NULL) == 0) {
            top[got] = 0;
            if (source_module_name(top, mods.f[i].name, sizeof mods.f[i].name) != 0) mods.f[i].name[0] = 0;
        }
    }
    int n_new = 0, n_merged = 0;
    for (int i = 0; i < up.n; i++) {
        card_file* uf = &up.f[i];
        char name[64], kept[256];
        /* a large new module (js.nb: 8.5 MB) is copied a piece at a time:
         * nothing to merge it with, and the watch has no room for it whole */
        if (top && uf->size >= (1u << 20)) {
            uint32_t got = 0;
            card_file* mf = NULL;
            if (fat_read_at(card, UPDATE_DIR, uf->fname, 0, (uint8_t*)top, 4096, &got, NULL) == 0) {
                top[got] = 0;
                if (source_module_name(top, name, sizeof name) == 0) {
                    for (int j = 0; j < mods.n && !mf; j++) if (!strcmp(mods.f[j].name, name)) mf = &mods.f[j];
                    if (!mf && card_copy_new(card, uf, &mods, name)) { n_new++; continue; }
                }
            }
        }
        char* ut = card_read_alloc(card, UPDATE_DIR, uf->fname, uf->size);
        if (!ut) {
            printf("[update] %s: cannot read it; left in UPDATE\n", uf->fname);
            UPDATE_NOTE("update: cannot read UPDATE/%s", uf->fname);
            continue;
        }
        if (source_module_name(ut, name, sizeof name) != 0) {
            printf("[update] %s: no // name: header; left in UPDATE\n", uf->fname);
            free(ut);
            continue;
        }
        card_file* mf = NULL;
        for (int j = 0; j < mods.n && !mf; j++) if (!strcmp(mods.f[j].name, name)) mf = &mods.f[j];
        char* ot = mf ? card_read_alloc(card, CARD_DIR, mf->fname, mf->size) : NULL;
        if (mf && !ot) {
            printf("[update] %s: cannot read %s; left in UPDATE\n", name, mf->fname);
            UPDATE_NOTE("update: cannot read MODULES/%s (%s)", mf->fname, name);
            free(ut);
            continue;
        }
        int len = 0;
        char* file = merge_update(ot, ut, &len, kept, sizeof kept);
        char fname[13];
        if (mf) snprintf(fname, sizeof fname, "%s", mf->fname);
        else update_fname(card, &mods, uf->fname, name, fname);
        if (file && fname[0] &&
            fat_write(card, CARD_DIR, fname, (const uint8_t*)file, (uint32_t)len) == 0) {
            if (mf) {
                n_merged++;
                mf->size = (uint32_t)len;
                if (kept[0]) printf("[update] %s: merged, kept %s\n", name, kept);
                else printf("[update] %s: merged\n", name);
            } else {
                n_new++;
                printf("[update] %s: new\n", name);
                int had = mods.n;
                card_files_cb(&mods, fname, (uint32_t)len);
                if (mods.n > had) snprintf(mods.f[had].name, sizeof mods.f[had].name, "%s", name);
            }
            if (fat_delete(card, UPDATE_DIR, uf->fname) != 0)
                printf("[update] %s: could not delete UPDATE/%s\n", name, uf->fname);
        } else {
            printf("[update] %s: could not write MODULES/%s; left in UPDATE\n", name, fname);
            UPDATE_NOTE("update: could not write MODULES/%s (%s): card full?", fname[0] ? fname : "?", name);
        }
        free(file);
        free(ot);
        free(ut);
    }
    printf("[update] %d new, %d merged\n", n_new, n_merged);
    if (n_new + n_merged) fat_delete(card, CARD_DIR, INDEX_FILE);   /* the load table is made again */
    free(top);
    free(up.f);
    free(mods.f);
}

/* Give the shell the card's FAT volume and load every module file on it.
 * This is where every module comes from: the kernel image has none. */
/* The footer value of `key` in a module file's text ("" if none). */
static int file_footer_num(const char* t, const char* key, int dflt) {
    char pat[40];
    snprintf(pat, sizeof pat, "\n// %s:", key);
    const char* p = NULL, *q = t;
    while ((q = strstr(q, pat)) != NULL) { p = q; q++; }     /* the last one */
    if (!p) return dflt;
    p += strlen(pat);
    while (*p == ' ') p++;
    return (*p >= '0' && *p <= '9') || *p == '-' ? atoi(p) : dflt;
}

/* The text of footer key `key` in a module file ("" if none), trimmed. */
static void file_footer_str(const char* t, const char* key, char* out, size_t max) {
    char pat[40];
    const char* p = NULL, *q = t;
    out[0] = 0;
    snprintf(pat, sizeof pat, "\n// %s:", key);
    while ((q = strstr(q, pat)) != NULL) { p = q; q++; }
    if (!p) return;
    p += strlen(pat);
    while (*p == ' ') p++;
    size_t n = 0;
    while (p[n] && p[n] != '\n' && n + 1 < max) { out[n] = p[n]; n++; }
    while (n && out[n - 1] == ' ') n--;
    out[n] = 0;
}

/* The modules that start first: ramload's footer `first` names them
 * (module names, in order), read with the mode before any module loads. */
static char g_boot_first[160];

/* Load on demand on a card: the ramload module's footer says the mode
 * (`disk: 1` parks the modules that allow it, `awake: N` of them at
 * most awake; `disk: 0` keeps every module loaded). Read from its file
 * before any module loads. A port that set park itself keeps it. */
/* states set aside by the last run are of no use now: SWAP emptied */
static int swap_list_cb(void* user, const char* fname, uint32_t size) {
    card_files* l = (card_files*)user;
    (void)size;
    if (l->n == l->cap) {
        int nc = l->cap ? l->cap * 2 : 16;
        card_file* nf = realloc(l->f, (size_t)nc * sizeof(card_file));
        if (!nf) return 1;
        l->f = nf; l->cap = nc;
    }
    snprintf(l->f[l->n++].fname, sizeof l->f[0].fname, "%s", fname);
    return 0;
}
static void swap_clear(shell_t* sh) {
    card_files sw = {0};
    if (fat_list(sh->card, SWAP_DIR, swap_list_cb, &sw) == 0)
        for (int i = 0; i < sw.n; i++) fat_delete(sh->card, SWAP_DIR, sw.f[i].fname);
    free(sw.f);
}

static void card_park_mode(shell_t* sh) {
    g_boot_first[0] = 0;
    if (!sh->card) return;
    uint32_t cap = 65536, len = 0;
    char* t = malloc(cap + 1);
    if (!t) return;
    if (fat_read(sh->card, CARD_DIR, "RAMLOAD.NB", (uint8_t*)t, cap, &len) == 0) {
        t[len] = 0;
        file_footer_str(t, "first", g_boot_first, sizeof g_boot_first);
        g_swap_on = file_footer_num(t, "swap", 1) == 1;
        g_aside_after_s = file_footer_num(t, "aside_after", 30);
        swap_clear(sh);
        g_keep_kb = file_footer_num(t, "keep", MEM_KEEP_KB);
        if (g_keep_kb < 64) g_keep_kb = 64;
        if (!sh->cfg.park) {
            sh->cfg.park = file_footer_num(t, "disk", 0) == 1;
            sh->cfg.park_awake = file_footer_num(t, "awake", 8);
            if (sh->cfg.park && sh->cfg.log_sink != 2)
                fprintf(stderr, "[park] disk mode: modules with park: 1 wait on the card, %d awake at most\n",
                        sh->cfg.park_awake);
        }
    }
    free(t);
}

/* ─── The boot phases ────────────────────────────────────────────────
 * Two general pieces, so that a module can show the boot (the boot
 * screen, bootscreen.nb, is one):
 *   - the modules that start first (ramload's footer `first`, e.g.
 *     "png bootscreen") are loaded before every other module;
 *   - the module that provides boot_phase(phase, n, total) is told how
 *     the boot goes: 0 when the first modules are there, 1 after each
 *     module file read or module started (n of total), and 2 once all
 *     have started, called again after the ms it returns until it
 *     returns 0 (then the session draws its first frame). After each
 *     call what it drew goes on the screen through the port's
 *     screen_put; sleep_ms waits.
 * No port screen_put, no provider, or a call that fails: nothing more
 * is asked, the boot goes on as before. When the boot is done the
 * first modules that allow it are parked (nothing is kept for it). */
static int  g_boot;              /* 0 none, 1 telling the boot, 2 done */
static int  g_boot_n, g_boot_total;
static int32_t g_boot_tick_ms;     /* time spent in phase 1 calls, for the log */
static char g_boot_mod[64];
static shell_t* g_boot_sh;

/* Find module `name`'s file in dir: only files whose 8.3 name starts as
 * the module's name would (its first 6 letters, as a computer, mcopy
 * and the update merge shorten it) are opened, and the first whose
 * header names it is the one. */
typedef struct { fat_fs* fs; const char* dir; const char* name; char pre[9]; char fname[13]; uint32_t size; } boot_find;
static int boot_find_cb(void* user, const char* fname, uint32_t size) {
    boot_find* f = (boot_find*)user;
    char head[512], nm[64];
    uint32_t got = 0;
    if (strncmp(fname, f->pre, strlen(f->pre)) != 0 || size == 0) return 0;
    if (fat_read_at(f->fs, f->dir, fname, 0, (uint8_t*)head, sizeof head - 1, &got, NULL) != 0) return 0;
    head[got] = 0;
    if (source_module_name(head, nm, sizeof nm) != 0 || strcmp(nm, f->name)) return 0;
    snprintf(f->fname, sizeof f->fname, "%s", fname);
    f->size = size;
    return 1;
}
static int card_find_module(fat_fs* fs, const char* dir, const char* name, char fname[13], uint32_t* size) {
    boot_find f = { fs, dir, name, "", "", 0 };
    int o = 0;
    for (const char* p = name; *p && o < 6; p++) {
        char c = *p;
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) c = '_';
        f.pre[o++] = c;
    }
    f.pre[o] = 0;
    fat_list(fs, dir, boot_find_cb, &f);
    if (!f.fname[0]) return -1;
    memcpy(fname, f.fname, 13);
    *size = f.size;
    return 0;
}

static int count_nb(void* user, const char* fname, uint32_t size) {
    size_t l = strlen(fname);
    (void)size;
    if (l > 3 && !strcmp(fname + l - 3, ".NB")) (*(int*)user)++;
    return 0;
}

/* For the screen when a module the system needs is missing: its file
 * in MODULES as the loader would find it, and the card's counts:
 * "DESKTOP.NB 156744 B, 198 .NB files, 150 modules". */
int shell_card_note(shell_t* sh, const char* name, char* out, int max) {
    char fname[13];
    uint32_t size = 0;
    int nfiles = 0, n = 0;
    if (!sh || !sh->card) return snprintf(out, (size_t)max, "no card in use");
    fat_list(sh->card, CARD_DIR, count_nb, &nfiles);
    if (card_find_module(sh->card, CARD_DIR, name, fname, &size) == 0)
        n = snprintf(out, (size_t)max, "%s %u B", fname, (unsigned)size);
    else
        n = snprintf(out, (size_t)max, "no file for %s", name);
    if (n < max) snprintf(out + n, (size_t)(max - n), ", %d .NB files, %d modules", nfiles, sh->n_apps);
    return (int)strlen(out);
}

/* The next name of a list "a b, c" (0 at its end). */
static int next_word(const char** pp, char* out, int max) {
    const char* p = *pp;
    int n = 0;
    while (*p == ' ' || *p == ',') p++;
    while (*p && *p != ' ' && *p != ',') { if (n < max - 1) out[n++] = *p; p++; }
    out[n] = 0;
    *pp = p;
    return n;
}

/* What the boot module drew, onto the screen. */
static void boot_present(void) {
    int x0, y0, x1, y1;
    shell_t* sh = g_boot_sh;
    if (!host_draw_take_present("host_draw")) return;
    if (!host_draw_take_dirty("host_draw", &x0, &y0, &x1, &y1)) return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > sh->cfg.canvas_width) x1 = sh->cfg.canvas_width;
    if (y1 > sh->cfg.canvas_height) y1 = sh->cfg.canvas_height;
    if (x1 > x0 && y1 > y0)
        sh->cfg.screen_put(x0, y0, x1, y1, host_draw_pixels("host_draw"), sh->cfg.canvas_width);
}

/* boot_phase(phase, n, total) in the boot module: its answer, or -1 if
 * the call failed (then it is not asked again). */
static int boot_call(int phase) {
    wasm_val a[3] = { { .t = WT_I32, .v.i32 = phase }, { .t = WT_I32, .v.i32 = g_boot_n },
                      { .t = WT_I32, .v.i32 = g_boot_total } }, r = {0};
    int rc = shell_call(g_boot_sh, g_boot_mod, "boot_phase", a, 3, &r);
    boot_present();
    if (rc != K_OK) {
        fprintf(stderr, "[boot] %s.boot_phase: %s; no more boot phases\n", g_boot_mod, kernel_strerror(rc));
        g_boot = 2;
        return -1;
    }
    return r.v.i32;
}

/* The first modules: loaded, then the boot module told phase 0. */
static void boot_first(shell_t* sh, card_scan* cs) {
    char name[64], fname[13];
    g_boot = 0;
    g_boot_n = 0;
    g_boot_tick_ms = 0;
    g_boot_total = 0;
    g_boot_sh = sh;
    int32_t t0 = host_time_now_ms();
    for (const char* p = g_boot_first; next_word(&p, name, sizeof name); ) {
        uint32_t size;
        if (find_app_by_name(sh, name)) continue;
        g_loading_first = 1;
        if (card_find_module(sh->card, CARD_DIR, name, fname, &size) == 0) card_load_one(cs, fname, size);
        else if (sh->cfg.log_sink != 2) fprintf(stderr, "[boot] first: %s is not on the card\n", name);
        g_loading_first = 0;
    }
    if (!sh->cfg.screen_put || !sh->cfg.enable_draw ||
        kernel_provider(sh->k, "boot_phase", g_boot_mod, sizeof g_boot_mod) != 1)
        return;
    fat_list(sh->card, CARD_DIR, count_nb, &g_boot_total);
    g_boot = 1;
    g_boot_n = cs->loaded;
    int32_t t1 = host_time_now_ms();
    boot_call(0);
    if (sh->cfg.log_sink != 2)
        fprintf(stderr, "[boot] %s tells the boot (%d modules first, loaded in %d ms; phase 0 %d ms)\n",
                g_boot_mod, cs->loaded, (int)(t1 - t0), (int)(host_time_now_ms() - t1));
}

/* A module file read or a module started. */
static void boot_tick(void) {
    if (g_boot != 1) return;
    int32_t t0 = host_time_now_ms();
    g_boot_n++;
    boot_call(1);
    g_boot_tick_ms += host_time_now_ms() - t0;
}

/* Every module has started: the boot module's last steps, then the
 * first modules that allow it go back to the card. */
static void boot_close(void) {
    char name[64];
    if (g_boot != 1) return;
    int32_t t0 = host_time_now_ms();
    int calls = 0, w;
    while ((w = boot_call(2)) > 0 && calls++ < 500) {
        if (w > 1000) w = 1000;
        if (g_boot_sh->cfg.sleep_ms) g_boot_sh->cfg.sleep_ms(w);
    }
    g_boot = 2;
    printf("[boot] %s: %d calls while loading took %d ms; the last phase %d ms\n", g_boot_mod,
           g_boot_n, (int)g_boot_tick_ms, (int)(host_time_now_ms() - t0));
    for (const char* p = g_boot_first; next_word(&p, name, sizeof name); ) {
        app_t* a = find_app_by_name(g_boot_sh, name);
        if (a && app_parkable(g_boot_sh, a)) app_park(g_boot_sh, a);
    }
}

/* The system's parts first (pass 1, in the card's order), then what the
 * person opens (apps, system tools, faces, documents, pictures, devices),
 * then the rest (notes and stubs, data, libraries, examples), each
 * smallest first (pass 2): when a card holds more than fits (the Pi's
 * whole set on the watch), the things with a window load and as many
 * as possible; the large ones are left on the card, said. */
static int card_size_cmp(const void* x, const void* y) {
    const card_file* a = x, *b = y;
    if (a->name[0] != b->name[0]) return a->name[0] - b->name[0];
    return a->size < b->size ? -1 : a->size > b->size ? 1 : strcmp(a->fname, b->fname);
}
static char card_rank(shell_t* sh, const char* fname, uint32_t size) {
    static const char* first[] = { "app", "system", "face", "document", "picture",
                                   "program", "device", "input", "folder", NULL };
    char top[1025], v[24];
    uint32_t got = 0;
    if (idx_top(fname, size, top, sizeof top) != 0) {
        if (fat_read_at(sh->card, CARD_DIR, fname, 0, (uint8_t*)top, sizeof top - 1, &got, NULL) != 0) return 1;
        top[got] = 0;
    }
    if (!header_value(top, "category", v, sizeof v)) return 1;
    for (int i = 0; first[i]; i++) if (!strcmp(v, first[i])) return 0;
    return 1;
}
static void card_load_passes(shell_t* sh, card_scan* cs) {
    if (!sh->card) return;
    /* the first group: ramload's `first` (the boot screen and the
     * picture decoder), by name, before pass 1 */
    cs->pass = 0;
    boot_first(sh, cs);
    cs->pass = 1;
    fat_list(sh->card, CARD_DIR, card_load_one, cs);
    card_files l = { NULL, 0, 0 };
    fat_list(sh->card, CARD_DIR, card_files_cb, &l);
    for (int i = 0; i < l.n; i++) l.f[i].name[0] = card_rank(sh, l.f[i].fname, l.f[i].size);
    if (l.n > 1) qsort(l.f, (size_t)l.n, sizeof l.f[0], card_size_cmp);
    cs->pass = 2;
    for (int i = 0; i < l.n; i++) card_load_one(cs, l.f[i].fname, l.f[i].size);
    free(l.f);
}

int shell_use_card(shell_t* sh, void* fat_volume) {
    card_scan cs = { sh, 0, 0, NULL, 0 };
    sh->card = (fat_fs*)fat_volume;
    g_fat = sh->card;
    if (sh->card) card_apply_updates(sh->card);
    card_park_mode(sh);
    /* the system's modules first, then those from elsewhere (each into a
     * domain of its own): a foreign file can never take a system name */
    cs.dir = CARD_DIR;
    if (sh->card && sh->cfg.park) idx_read(sh->card);
    card_load_passes(sh, &cs);
    idx_write(sh);
    cs.pass = 0;
    cs.dir = FOREIGN_DIR;
    if (sh->card) fat_list(sh->card, FOREIGN_DIR, card_load_one, &cs);
    return cs.loaded;
}

static int read_caller_str(uint32_t addr, char* out, size_t max) {
    size_t got = 0;
    if (!g_primary_rt ||
        nb_runtime_mem_read(g_primary_rt, addr, (uint8_t*)out, max - 1, &got) != 0)
        return -1;
    out[got] = 0;
    out[max - 1] = 0;
    return 0;
}

/* host_data_read(mod_addr, block_addr, dst_addr, max) -> i32
 * Copy a module's data block into the caller's memory. Returns the
 * number of bytes copied, or -1 if the module has no such block. */
static int hs_data_read(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    int32_t rv = -1;
    char mod[64], blk[24];
    if (n_args == 4 && read_caller_str((uint32_t)args[0].v.i32, mod, sizeof(mod)) == 0 &&
        read_caller_str((uint32_t)args[1].v.i32, blk, sizeof(blk)) == 0) {
        app_t* a = find_app_by_name(sh, mod);
        int i = a ? data_find(a, blk, 0) : -1;
        if (i >= 0 && a->blk[i].lazy) {
            /* a block left in the file: read from the card */
            int n = a->blk[i].len < args[3].v.i32 ? a->blk[i].len : args[3].v.i32;
            char* t = n > 0 ? malloc((size_t)n) : NULL;
            rv = 0;
            if (t) {
                n = data_read_at(a, i, 0, t, (uint32_t)n);
                if (nb_runtime_mem_write(g_primary_rt, (uint32_t)args[2].v.i32, (const uint8_t*)t, (size_t)n) == 0) rv = n;
                free(t);
            }
        } else if (i >= 0) {
            int n = a->blk[i].len < args[3].v.i32 ? a->blk[i].len : args[3].v.i32;
            if (n < 0) n = 0;
            if (n == 0 || nb_runtime_mem_write(g_primary_rt, (uint32_t)args[2].v.i32,
                                               (const uint8_t*)a->blk[i].text, (size_t)n) == 0)
                rv = n;
        }
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

/* host_data_size(mod_addr, block_addr) -> i32: how many bytes of text
 * a module's data block holds, -1 if no such block. With
 * host_data_read_at a module reads any block a piece at a time, however
 * large: a block of more than 64 KB stays in the module's file on the
 * card and is read from there as asked. */
static int hs_data_size(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    int32_t rv = -1;
    char mod[64], blk[24];
    if (n_args == 2 && read_caller_str((uint32_t)args[0].v.i32, mod, sizeof(mod)) == 0 &&
        read_caller_str((uint32_t)args[1].v.i32, blk, sizeof(blk)) == 0) {
        app_t* a = find_app_by_name(sh, mod);
        int i = a ? data_find(a, blk, 0) : -1;
        if (i >= 0) rv = a->blk[i].len;
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

/* host_data_read_at(mod_addr, block_addr, off, dst_addr, n) -> i32:
 * bytes off .. off+n-1 of the block's text into dst; how many (fewer at
 * its end), -1 if no such block. */
static int hs_data_read_at(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    int32_t rv = -1;
    char mod[64], blk[24];
    if (n_args == 5 && args[2].v.i32 >= 0 && args[4].v.i32 >= 0 &&
        read_caller_str((uint32_t)args[0].v.i32, mod, sizeof(mod)) == 0 &&
        read_caller_str((uint32_t)args[1].v.i32, blk, sizeof(blk)) == 0) {
        app_t* a = find_app_by_name(sh, mod);
        int i = a ? data_find(a, blk, 0) : -1;
        if (i >= 0) {
            uint32_t n = (uint32_t)args[4].v.i32;
            char* t = n ? malloc(n) : NULL;
            rv = 0;
            if (t) {
                int got = data_read_at(a, i, (uint32_t)args[2].v.i32, t, n);
                rv = got > 0 && nb_runtime_mem_write(g_primary_rt, (uint32_t)args[3].v.i32,
                                                     (const uint8_t*)t, (size_t)got) == 0 ? got : 0;
                free(t);
            }
        }
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

/* host_dirty_seq() -> i32 — changes every time a module's footer, saved
 * data or text changes (see g_dirty_seq). */
static int hs_dirty_seq(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user; (void)args; (void)n_args;
    if (result) { result->t = WT_I32; result->v.i32 = g_dirty_seq; }
    return K_OK;
}

/* host_data_write(mod_addr, block_addr, src_addr, len) -> i32
 * Replace a module's data block with len bytes from the caller's memory,
 * creating the block if needed. The block is saved at the next idle
 * moment and its name is recorded in the module's Cas10 footer. A block
 * whose name starts with ~ is a working block: other modules can read
 * it, but it is never saved and never listed in the footer. */
/* Replace block `blk` of module `a` with text[0..len). A block whose
 * name starts with ~ is a working block: shown, never saved. */
static void data_put(app_t* a, const char* blk, const char* text, int len) {
    int i = data_find(a, blk, 1);
    if (i < 0) return;
    int working = blk[0] == '~';
    if (a->blk[i].lazy || a->blk[i].len != len || (len && memcmp(a->blk[i].text, text, (size_t)len))) {
        data_set(a, i, text, len);
        if (!working) { a->blk[i].dirty = 1; g_dirty_seq++; chg_add_block(a, blk); }
    }
    /* the footer points at the saved blocks by name */
    if (!working) {
        char list[48] = {0};
        for (int b = 0; b < a->n_blk; b++) {
            if (a->blk[b].name[0] == '~') continue;
            if (strlen(list) + strlen(a->blk[b].name) + 2 >= sizeof(list)) break;
            if (list[0]) strcat(list, " ");
            strcat(list, a->blk[b].name);
        }
        cas10_set(a, "data", list);
    }
}

/* THE WRITE CLAMP'S PLACE (the person, 2026-12-07: "make sure the tie in
 * for write cap is possible"): every block write and card append passes
 * its byte count here first. Today it allows all (no cap: "the sd is 32
 * gig"). Wiring a cap = this one function asking meter.nb
 * meter_use(2, bytes) (kind 2: card write, built and switched off) and
 * refusing on 0; nothing else changes. */
static int write_allowed(int bytes) {
    (void)bytes;
    return 1;
}

/* No size cap (the person, 2026-12-07: "realistically there shouldn't be
 * a cap"): a block is as long as the writer's memory holds; the copy is
 * malloc'd for the call. */
static int hs_data_write(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    char* buf = NULL;
    int32_t rv = -1;
    char mod[64], blk[24];
    if (n_args == 4 && args[3].v.i32 >= 0 &&
        (buf = malloc((size_t)args[3].v.i32 + 1)) != NULL &&
        read_caller_str((uint32_t)args[0].v.i32, mod, sizeof(mod)) == 0 &&
        read_caller_str((uint32_t)args[1].v.i32, blk, sizeof(blk)) == 0) {
        app_t* a = find_app_by_name(sh, mod);
        int i = a ? data_find(a, blk, 1) : -1;
        size_t got = 0;
        int len = args[3].v.i32;
        if (i >= 0 && (len == 0 ||
            (nb_runtime_mem_read(g_primary_rt, (uint32_t)args[2].v.i32,
                                 (uint8_t*)buf, (size_t)len, &got) == 0 && (int)got == len))) {
            /* A working block (~name) is never saved: no change to the
             * file. Any other block of another module is, and the
             * writer's clamp may refuse it. */
            int changed = a->blk[i].lazy || a->blk[i].len != len || (len && memcmp(a->blk[i].text, buf, (size_t)len));
            if (blk[0] == '~' || (kernel_write_check(sh->k, a->name, changed) == K_OK &&
                                  (!changed || write_allowed(len)))) {
                data_put(a, blk, buf, len);
                rv = len;
            }
        }
    }
    free(buf);
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

/* Data blocks for host services written in C (the cortex service keeps
 * its weights in the file of the module that uses them). Read: the
 * length copied, -1 no such block, -2 no such module. */
static shell_t* g_data_shell;
static int shell_data_get(const char* mod, const char* blk, char* out, int max) {
    app_t* a = g_data_shell ? find_app_by_name(g_data_shell, mod) : NULL;
    if (!a) return -2;
    int i = data_find(a, blk, 0);
    if (i < 0) return -1;
    int n = a->blk[i].len < max ? a->blk[i].len : max;
    if (n > 0) n = data_read_at(a, i, 0, out, (uint32_t)n);
    return n;
}
/* The running module's name (the caller of a host service). */
static int shell_caller_name(char* out, size_t max) {
    app_t* a = g_data_shell && g_primary_rt ? find_app_by_runtime(g_data_shell, g_primary_rt) : NULL;
    if (!a || !a->name) return -1;
    snprintf(out, max, "%s", a->name);
    return 0;
}
static int shell_data_put(const char* mod, const char* blk, const char* text, int len) {
    app_t* a = g_data_shell ? find_app_by_name(g_data_shell, mod) : NULL;
    if (!a || len < 0) return -1;
    data_put(a, blk, text, len);
    return 0;
}

/* Copy a C string into the caller's memory (NUL-terminated, truncated to
 * max). Returns the length written, or -1. */
static int write_caller_str(uint32_t addr, int max, const char* s) {
    if (!g_primary_rt || max <= 0 || !s) return -1;
    int n = (int)strlen(s);
    if (n > max - 1) n = max - 1;
    if (n > 0 && nb_runtime_mem_write(g_primary_rt, addr, (const uint8_t*)s, (size_t)n) != 0)
        return -1;
    uint8_t z = 0;
    if (nb_runtime_mem_write(g_primary_rt, addr + (uint32_t)n, &z, 1) != 0) return -1;
    return n;
}

/* Find "// key: value" in the header (the comment lines before the first
 * line of code). Returns 1 and copies the value if present. */
static int header_value(const char* src, const char* key, char* out, size_t max) {
    size_t kl = strlen(key);
    /* a key is one word on one line: one with a line break in it matched
     * across the end of a line, and the value's length went negative (a
     * read past the module's text, host_cas9_get) */
    if (!kl || strpbrk(key, "\r\n:") || !max) return 0;
    const char* p = src;
    while (*p) {
        const char* eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        const char* q = p;
        while (*q == ' ' || *q == '\t') q++;
        if (len && !(q[0] == '/' && q[1] == '/') && q < p + len) break;   /* code begins */
        if (q[0] == '/' && q[1] == '/') {
            q += 2;
            while (*q == ' ') q++;
            if (!strncmp(q, key, kl) && q[kl] == ':') {
                q += kl + 1;
                while (*q == ' ') q++;
                if (q > p + len) return 0;          /* never past this line */
                size_t vl = (size_t)(p + len - q);
                while (vl > 0 && (q[vl-1] == ' ' || q[vl-1] == '\r')) vl--;
                if (vl >= max) vl = max - 1;
                memcpy(out, q, vl);
                out[vl] = 0;
                return 1;
            }
        }
        if (!eol) break;
        p = eol + 1;
    }
    return 0;
}

/* host_cas9_get(mod_addr, key_addr, dst_addr, max) -> i32
 * A field of a module's Cas9 header as text: name, version, category,
 * description, format, decoder, memory, init, or any other "// key:"
 * line of the header (for example tick or key). Returns its length, or
 * -1 if the module is not an NB module or has no such field. */
static int hs_cas9_get(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    int32_t rv = -1;
    char mod[64], key[24], num[16];
    if (n_args == 4 && read_caller_str((uint32_t)args[0].v.i32, mod, sizeof(mod)) == 0 &&
        read_caller_str((uint32_t)args[1].v.i32, key, sizeof(key)) == 0) {
        app_t* a = find_app_by_name(sh, mod);
        const nb_meta* m = (a && a->mod) ? nb_module_meta(a->mod) : NULL;
        const char* v = NULL;
        if (m) {
            if      (!strcmp(key, "name"))        v = a->name;
            else if (!strcmp(key, "version"))     v = m->version;
            else if (!strcmp(key, "category"))    v = m->category;
            else if (!strcmp(key, "description")) v = m->description;
            else if (!strcmp(key, "format"))      v = m->format ? m->format : "nb";
            else if (!strcmp(key, "decoder"))     v = m->decoder;
            else if (!strcmp(key, "init"))        v = m->init ? m->init : "";
            else if (!strcmp(key, "memory")) {
                snprintf(num, sizeof(num), "%d", m->memory > 0 ? m->memory : 1);
                v = num;
            }
        }
        /* any other "// key: value" line of the header */
        char hv[96];
        if (!v && a && a->src && header_value(a->src, key, hv, sizeof(hv))) v = hv;
        /* parked (no parsed program): the defaults the parser would give */
        if (!v && a && !a->mod) {
            if      (!strcmp(key, "name"))   v = a->name;
            else if (!strcmp(key, "format")) v = "nb";
            else if (!strcmp(key, "memory")) v = "1";
            else if (!strcmp(key, "init"))   v = "";
        }
        if (v) rv = write_caller_str((uint32_t)args[2].v.i32, args[3].v.i32, v);
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

/* host_cas10_count(mod_addr) -> i32           number of footer parameters, -1 if no such module
 * host_cas10_key(mod_addr, i, dst, max) -> i32  name of the i-th parameter
 * host_cas10_val(mod_addr, i, dst, max) -> i32  its value as text
 * host_cas10_has(mod_addr, key_addr) -> i32     1 if the parameter is set:
 *                                               present and not empty */
static int hs_cas10_count(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    int32_t rv = -1;
    char mod[64];
    if (n_args == 1 && read_caller_str((uint32_t)args[0].v.i32, mod, sizeof(mod)) == 0) {
        app_t* a = find_app_by_name(sh, mod);
        if (a) rv = a->n_c10;
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}
static int hs_cas10_item(void* user, const wasm_val* args, int n_args, wasm_val* result, int want_val) {
    shell_t* sh = (shell_t*)user;
    int32_t rv = -1;
    char mod[64];
    if (n_args == 4 && read_caller_str((uint32_t)args[0].v.i32, mod, sizeof(mod)) == 0) {
        app_t* a = find_app_by_name(sh, mod);
        int i = args[1].v.i32;
        if (a && i >= 0 && i < a->n_c10)
            rv = write_caller_str((uint32_t)args[2].v.i32, args[3].v.i32,
                                  want_val ? a->c10[i].val : a->c10[i].key);
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}
static int hs_cas10_key(void* u, const wasm_val* a, int n, wasm_val* r) { return hs_cas10_item(u, a, n, r, 0); }
static int hs_cas10_val(void* u, const wasm_val* a, int n, wasm_val* r) { return hs_cas10_item(u, a, n, r, 1); }
static int hs_cas10_has(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    int32_t rv = 0;
    char mod[64], key[24];
    if (n_args == 2 && read_caller_str((uint32_t)args[0].v.i32, mod, sizeof(mod)) == 0 &&
        read_caller_str((uint32_t)args[1].v.i32, key, sizeof(key)) == 0) {
        app_t* a = find_app_by_name(sh, mod);
        const char* v = a ? cas10_get(a, key) : NULL;
        rv = v && v[0];
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

/* The module's file as it would be saved now, split into lines.
 *   host_mod_lines(mod_addr) -> i32                 number of lines, -1 if not an NB module
 *   host_mod_line(mod_addr, n, dst_addr, max) -> i32 text of line n, -1 past the end */
/* the text, in a buffer sized to the module (kept for the next line) */
static char*  g_modtext;
static size_t g_modtext_cap;
static int  g_modtext_len;
/* The text is composed again only when another module is asked for or
 * something changed (g_dirty_seq), so reading a file line by line (the
 * source view, which also measures its longest line) stays cheap. */
static app_t*      g_modtext_app;
static const char* g_modtext_src;
static uint32_t    g_modtext_seq;
static const char* g_modline_p;     /* where line g_modline_n starts */
static int         g_modline_n = -1;
static int modtext_load(shell_t* sh, uint32_t mod_addr) {
    char mod[64];
    if (read_caller_str(mod_addr, mod, sizeof(mod)) != 0) return -1;
    app_t* a = find_app_by_name(sh, mod);
    if (!a || !a->src) return -1;
    /* a parked module whose text stays on the card (A FULL CARD): the
     * file is the text, read back for this and cut again after, so
     * reading every module (the agent's `modules`, `read`) holds none */
    if (a == g_modtext_app && (a->src == g_modtext_src || a->src_cut) &&
        (uint32_t)g_dirty_seq == g_modtext_seq) return 0;
    int was_cut = a->src_cut;
    if (was_cut && app_src_full(sh, a) != 0) return -1;
    g_modtext_app = NULL;
    g_modline_n = -1;
    size_t need = strlen(a->src) + CAS10_MAX * (CAS10_VAL + 48) + CHG_MAX + 384;
    for (int k = 0; k < a->n_blk; k++)
        need += (a->blk[k].lazy ? (size_t)a->blk[k].fspan : (size_t)a->blk[k].len * 2) + 128;
    if (need > g_modtext_cap) {
        char* nb = realloc(g_modtext, need);
        if (!nb) { if (was_cut) app_src_cut(sh, a); return -1; }
        g_modtext = nb;
        g_modtext_cap = need;
    }
    g_modtext_len = compose_file(a, g_modtext, g_modtext_cap - 1);
    if (was_cut) app_src_cut(sh, a);
    if (g_modtext_len < 0) return -1;
    g_modtext[g_modtext_len] = 0;
    g_modtext_app = a;
    g_modtext_src = a->src;
    g_modtext_seq = (uint32_t)g_dirty_seq;
    return 0;
}
/* host_mod_text(mod, off, out, max) -> bytes: a module's whole text (its
 * file as it would be written: header, code, footer, blocks) from byte
 * off, at most max bytes, no line cut short (host_mod_line keeps 255);
 * 0 past the end, -1 no such module. The agent's tool (agentdo.nb) reads
 * a module whole with it before changing it. */
static int hs_mod_text(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    int32_t rv = -1;
    if (n_args == 4 && args[1].v.i32 >= 0 && args[3].v.i32 >= 0 &&
        modtext_load((shell_t*)user, (uint32_t)args[0].v.i32) == 0) {
        int off = args[1].v.i32, n = g_modtext_len - off;
        if (n < 0) n = 0;
        if (n > args[3].v.i32) n = args[3].v.i32;
        rv = 0;
        if (n > 0 && g_primary_rt &&
            nb_runtime_mem_write(g_primary_rt, (uint32_t)args[2].v.i32,
                                 (const uint8_t*)g_modtext + off, (size_t)n) == 0)
            rv = n;
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}
/* THE CARD, READ-ONLY (the SD inspector, sdinspect.nb): what is on the
 * card itself, not only the loaded modules. Only the system's modules
 * may ask; nothing here writes, renames or deletes.
 *   host_card_list(dir, i, out, max) -> the i-th entry of a folder ("" the
 *       top) as "d NAME" or "f NAME SIZE"; its length, -1 past the end
 *   host_card_read(dir, name, off, out, max) -> bytes read from off (at
 *       most max, 4096), -1 none */
/* THE VOLUMES (2026-12-02, the watch: the card that boot did not take
 * must still be looked at): volume 0 is the card in use; a port may add
 * others it mounted (the watch: the flash and the TF card), each with a
 * name. A folder "N:DIR" (or "N:" the top) is DIR on volume N; a plain
 * DIR is on volume 0. Writing (append, delete) is on volume 0 only.
 *   host_card_volume(i, out, max) -> volume i's name ("flash", "TF
 *       card"); its length, -1 past the last
 *   host_card_status(out, max) -> what the port found when it looked for
 *       its card at boot, for the person ("TF card: the card is exFAT:
 *       format it FAT32"); its length, 0 if the port said nothing */
#define MAX_VOLS 4
static fat_fs* g_vols[MAX_VOLS];
static char g_vol_names[MAX_VOLS][16] = { "card" };
static int g_n_vols = 1;
static char g_card_status[256];

void shell_card_status(shell_t* sh, const char* text) {
    (void)sh;
    snprintf(g_card_status, sizeof g_card_status, "%s", text ? text : "");
}
int shell_add_volume(shell_t* sh, void* fat_volume, const char* name) {
    int i = (fat_fs*)fat_volume == sh->card ? 0 : g_n_vols;
    if (i >= MAX_VOLS || !fat_volume) return -1;
    for (int j = 1; j < g_n_vols; j++) if (g_vols[j] == fat_volume) i = j;
    if (i == g_n_vols) g_n_vols++;
    g_vols[i] = (fat_fs*)fat_volume;
    snprintf(g_vol_names[i], sizeof g_vol_names[i], "%s", name ? name : "");
    return i;
}
static fat_fs* vol_dir(shell_t* sh, const char* raw, char* dir, size_t max) {
    int v = 0;
    if (raw[0] >= '0' && raw[0] <= '9' && raw[1] == ':') { v = raw[0] - '0'; raw += 2; }
    snprintf(dir, max, "%s", raw);
    if (v == 0) return sh->card;
    return v < g_n_vols ? g_vols[v] : NULL;
}
static int hs_card_volume(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    int32_t rv = -1;
    int i = n_args == 3 ? args[0].v.i32 : -1;
    if (i >= 0 && i < g_n_vols && (i ? g_vols[i] != NULL : sh->card != NULL))
        rv = write_caller_str((uint32_t)args[1].v.i32, args[2].v.i32, g_vol_names[i]);
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}
static int hs_load_failed(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user;
    int32_t rv = -1;
    int i = n_args == 3 ? args[0].v.i32 : -2;
    if (i == -1) rv = g_nl_n;
    else if (i >= 0 && i < g_nl_n && i < NL_MAX) {
        char line[160];
        if (g_nl[i].name[0])
            snprintf(line, sizeof line, "%s (%s): %s", g_nl[i].name, g_nl[i].file, g_nl[i].why);
        else
            snprintf(line, sizeof line, "%s: %s", g_nl[i].file, g_nl[i].why);
        rv = write_caller_str((uint32_t)args[1].v.i32, args[2].v.i32, line);
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}
static int hs_card_status(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user;
    int32_t rv = 0;
    if (n_args == 2 && g_card_status[0])
        rv = write_caller_str((uint32_t)args[0].v.i32, args[1].v.i32, g_card_status);
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

typedef struct { int want, at; char line[48]; } card_pick;
static int card_pick_cb(void* user, const char* name, uint32_t size, int is_dir) {
    card_pick* c = user;
    if (c->at++ != c->want) return 0;
    if (is_dir) snprintf(c->line, sizeof c->line, "d %s", name);
    else snprintf(c->line, sizeof c->line, "f %s %u", name, (unsigned)size);
    return 1;
}
static int hs_card_list(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    int32_t rv = -1;
    char raw[16], dir[16];
    fat_fs* fs;
    if (n_args == 4 && kernel_caller_is_system(sh->k) && args[1].v.i32 >= 0 &&
        read_caller_str((uint32_t)args[0].v.i32, raw, sizeof raw) == 0 &&
        (fs = vol_dir(sh, raw, dir, sizeof dir)) != NULL) {
        card_pick c = { args[1].v.i32, 0, "" };
        if (fat_list_all(fs, dir, card_pick_cb, &c) == 0 && c.line[0])
            rv = write_caller_str((uint32_t)args[2].v.i32, args[3].v.i32, c.line);
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}
static int hs_card_read(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    int32_t rv = -1;
    char raw[16], dir[16], name[16];
    static uint8_t buf[4096];
    fat_fs* fs;
    if (n_args == 5 && kernel_caller_is_system(sh->k) && args[2].v.i32 >= 0 &&
        args[4].v.i32 > 0 && g_primary_rt &&
        read_caller_str((uint32_t)args[0].v.i32, raw, sizeof raw) == 0 &&
        read_caller_str((uint32_t)args[1].v.i32, name, sizeof name) == 0 &&
        (fs = vol_dir(sh, raw, dir, sizeof dir)) != NULL) {
        uint32_t n = (uint32_t)args[4].v.i32, got = 0;
        if (n > sizeof buf) n = sizeof buf;
        if (fat_read_at(fs, dir, name, (uint32_t)args[2].v.i32, buf, n, &got, NULL) == 0 &&
            (got == 0 || nb_runtime_mem_write(g_primary_rt, (uint32_t)args[3].v.i32, buf, got) == 0))
            rv = (int32_t)got;
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

/* WRITING TO THE CARD (2026-12-01: every file becomes a module; wrap.nb
 * writes a module file a piece at a time, never whole in memory). For
 * system modules only, as reading is:
 *   host_card_append(dir, name, buf, n) -> n: n bytes added to the end
 *       of the file (made, with its folder, if missing); -1 refused. A
 *       loaded module's own file is never written this way (the shell
 *       writes those), nor anything in UPDATE.
 *   host_card_delete(dir, name) -> 0, -1: a file removed; never a
 *       loaded module's own file, nothing in FOREIGN or UPDATE (wrap.nb
 *       removes a module file it could not finish).
 *   host_card_rescan() -> how many: module files that appeared in
 *       MODULES since boot loaded and started (shell_rescan_card). */
static int card_name_ok(const char* dir, const char* name) {
    return name[0] && !strchr(name, '/') && !strchr(dir, '/') && !strchr(dir, ':') &&
           strcmp(dir, "UPDATE") != 0;
}
static int hs_card_append(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    int32_t rv = -1;
    char dir[16], name[16];
    if (n_args == 4 && sh->card && kernel_caller_is_system(sh->k) && args[3].v.i32 >= 0 &&
        args[3].v.i32 <= 65536 && g_primary_rt &&
        read_caller_str((uint32_t)args[0].v.i32, dir, sizeof dir) == 0 &&
        read_caller_str((uint32_t)args[1].v.i32, name, sizeof name) == 0 && card_name_ok(dir, name)) {
        int mine = 0;
        for (int i = 0; i < sh->n_apps; i++)
            if ((*sh->apps[i]).name && !strcasecmp((*sh->apps[i]).fname, name) &&
                !strcmp(app_dir((sh->apps[i])), dir)) mine = 1;
        uint32_t n = (uint32_t)args[3].v.i32;
        uint8_t* t = n ? malloc(n) : NULL;
        size_t got = 0;
        if (!mine && write_allowed((int)n) && (n == 0 || (t && nb_runtime_mem_read(g_primary_rt, (uint32_t)args[2].v.i32, t, n, &got) == 0 && got == n)) &&
            fat_append(sh->card, dir, name, t, n) == 0)
            rv = (int32_t)n;
        free(t);
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}
static int hs_card_delete(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    int32_t rv = -1;
    char dir[16], name[16];
    if (n_args == 2 && sh->card && kernel_caller_is_system(sh->k) &&
        read_caller_str((uint32_t)args[0].v.i32, dir, sizeof dir) == 0 &&
        read_caller_str((uint32_t)args[1].v.i32, name, sizeof name) == 0 && card_name_ok(dir, name) &&
        strcmp(dir, FOREIGN_DIR) != 0) {
        int mine = 0;
        for (int i = 0; i < sh->n_apps; i++)
            if ((*sh->apps[i]).name && !strcasecmp((*sh->apps[i]).fname, name) &&
                !strcmp(app_dir((sh->apps[i])), dir)) mine = 1;
        if (!mine) rv = fat_delete(sh->card, dir, name);
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}
static int hs_card_rescan(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    (void)args; (void)n_args;
    int32_t rv = kernel_caller_is_system(sh->k) ? shell_rescan_card(sh) : -1;
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

static int hs_mod_lines(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    int32_t rv = -1;
    if (n_args == 1 && modtext_load((shell_t*)user, (uint32_t)args[0].v.i32) == 0) {
        rv = 0;
        for (int i = 0; i < g_modtext_len; i++) if (g_modtext[i] == '\n') rv++;
        if (g_modtext_len && g_modtext[g_modtext_len - 1] != '\n') rv++;
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}
static int hs_mod_line(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    int32_t rv = -1;
    if (n_args == 4 && args[1].v.i32 >= 0 &&
        modtext_load((shell_t*)user, (uint32_t)args[0].v.i32) == 0) {
        const char* p = g_modtext;
        int n = args[1].v.i32;
        if (g_modline_n >= 0 && g_modline_n <= n) { p = g_modline_p; n -= g_modline_n; }
        while (n > 0 && p) { p = strchr(p, '\n'); if (p) p++; n--; }
        if (p) { g_modline_p = p; g_modline_n = args[1].v.i32; }
        if (p && *p) {
            const char* e = strchr(p, '\n');
            size_t len = e ? (size_t)(e - p) : strlen(p);
            char line[256];
            if (len > sizeof(line) - 1) len = sizeof(line) - 1;
            memcpy(line, p, len);
            line[len] = 0;
            rv = write_caller_str((uint32_t)args[2].v.i32, args[3].v.i32, line);
        }
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

/* host_cas10_default(mod_addr, key_addr, value_addr)
 * Give a module a parameter with a text value, only if it does not have
 * it already, or has it only as an earlier default (so a changed default
 * reaches the modules that never chose their own). This is how a module
 * receives its starting parameters: it does not mark the module as
 * changed. The key takes its place among the shared parameters (the
 * order in which defaults are offered; see g_shared), and is written
 * into the module's file the next time that file is saved. */
static int hs_cas10_default(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    shell_t* sh = (shell_t*)user;
    char mod[64], key[24], val[CAS10_VAL];
    if (n_args == 3 && read_caller_str((uint32_t)args[0].v.i32, mod, sizeof(mod)) == 0 &&
        read_caller_str((uint32_t)args[1].v.i32, key, sizeof(key)) == 0 &&
        read_caller_str((uint32_t)args[2].v.i32, val, sizeof(val)) == 0) {
        app_t* a = find_app_by_name(sh, mod);
        int had = 0;
        if (key[0]) {
            int s = shared_find(key);
            if (s < 0 && g_n_shared < CAS10_MAX) {
                s = g_n_shared++;
                snprintf(g_shared[s].key, sizeof g_shared[s].key, "%s", key);
                g_shared_gen++;
            }
            if (s >= 0) snprintf(g_shared[s].val, sizeof g_shared[s].val, "%s", val);
        }
        if (a && a->c10_gen != g_shared_gen) c10_order(a);
        for (int i = 0; a && i < a->n_c10; i++)
            if (!strcmp(a->c10[i].key, key)) had = a->c10[i].dflt ? 1 : 2;
        if (a && key[0] && strcmp(key, "changed") && had != 2) {
            int was = a->c10_dirty;
            cas10_set(a, key, val);
            a->c10_dirty = was;
            for (int i = 0; i < a->n_c10; i++)
                if (!strcmp(a->c10[i].key, key)) a->c10[i].dflt = 1;
        }
    }
    return K_OK;
}

/* host_cas10_put(mod_addr, key_addr, value_addr)
 * Set a parameter in a module's footer to a text value, which may hold
 * several numbers ("bg: 14 14 26"). Like host_cas10_set, a changed value
 * marks the footer dirty and is saved at the next idle moment. */
static int hs_cas10_put(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    shell_t* sh = (shell_t*)user;
    char mod[64], key[24], val[CAS10_VAL];
    if (n_args == 3 && read_caller_str((uint32_t)args[0].v.i32, mod, sizeof(mod)) == 0 &&
        read_caller_str((uint32_t)args[1].v.i32, key, sizeof(key)) == 0 &&
        read_caller_str((uint32_t)args[2].v.i32, val, sizeof(val)) == 0) {
        app_t* a = find_app_by_name(sh, mod);
        if (a && key[0] && strcmp(key, "changed") && footer_write_ok(a, key, val)) {
            const char* old = cas10_get(a, key);
            if (!old || strcmp(old, val)) chg_add(a, key);
            cas10_set(a, key, val);
        }
    }
    return K_OK;
}

/* host_cas10_str(mod_addr, key_addr, dst_addr, max) -> i32
 * A parameter's value as text. Returns its length, or -1 if absent. */
static int hs_cas10_str(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    int32_t rv = -1;
    char mod[64], key[24];
    if (n_args == 4 && read_caller_str((uint32_t)args[0].v.i32, mod, sizeof(mod)) == 0 &&
        read_caller_str((uint32_t)args[1].v.i32, key, sizeof(key)) == 0) {
        app_t* a = find_app_by_name(sh, mod);
        const char* v = a ? cas10_get(a, key) : NULL;
        if (v) rv = write_caller_str((uint32_t)args[2].v.i32, args[3].v.i32, v);
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

/* host_cas10_num(mod_addr, key_addr, index, default) -> i32
 * The index-th whole number in a parameter's value, for values that hold
 * several ("bg: 14 14 26"). Returns default if there is no such number. */
static int hs_cas10_num(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    int32_t rv = n_args == 4 ? args[3].v.i32 : 0;
    char mod[64], key[24];
    if (n_args == 4 && read_caller_str((uint32_t)args[0].v.i32, mod, sizeof(mod)) == 0 &&
        read_caller_str((uint32_t)args[1].v.i32, key, sizeof(key)) == 0) {
        app_t* a = find_app_by_name(sh, mod);
        const char* v = a ? cas10_get(a, key) : NULL;
        for (int i = 0; v && *v; i++) {
            while (*v == ' ') v++;
            if (!*v) break;
            char* end;
            long n = strtol(v, &end, 10);
            if (end == v) break;
            if (i == args[2].v.i32) { rv = (int32_t)n; break; }
            v = end;
        }
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

/* host_cas10_get(mod_addr, key_addr, default) -> i32
 * A numeric parameter from a module's footer, or `default` if absent. */
static int hs_cas10_get(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    int32_t rv = n_args == 3 ? args[2].v.i32 : 0;
    char mod[64], key[24];
    if (n_args == 3 && read_caller_str((uint32_t)args[0].v.i32, mod, sizeof(mod)) == 0 &&
        read_caller_str((uint32_t)args[1].v.i32, key, sizeof(key)) == 0) {
        app_t* a = find_app_by_name(sh, mod);
        const char* v = a ? cas10_get(a, key) : NULL;
        if (v && v[0]) rv = (int32_t)atoi(v);
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

/* host_cas10_set(mod_addr, key_addr, value)
 * Set a numeric parameter in a module's footer. A changed value marks
 * the footer dirty; it is written to storage at the next idle moment. */
static int hs_cas10_set(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    shell_t* sh = (shell_t*)user;
    char mod[64], key[24], val[16];
    if (n_args == 3 && read_caller_str((uint32_t)args[0].v.i32, mod, sizeof(mod)) == 0 &&
        read_caller_str((uint32_t)args[1].v.i32, key, sizeof(key)) == 0) {
        app_t* a = find_app_by_name(sh, mod);
        if (a) {
            snprintf(val, sizeof(val), "%d", (int)args[2].v.i32);
            if (strcmp(key, "changed") && footer_write_ok(a, key, val)) {
                const char* old = cas10_get(a, key);
                if (!old || strcmp(old, val)) chg_add(a, key);
                cas10_set(a, key, val);
            }
            /* its window closed (the desktop says `open: 0`): a module
             * that can be parked goes back at once, so what is not
             * running holds no memory (it is built again when opened) */
            if (!strcmp(key, "open") && args[2].v.i32 == 0 && app_parkable(sh, a))
                app_park(sh, a);
            /* one that stays (not parkable): what it holds but no longer
             * uses goes back (the room kept above, the zero granules at
             * the end), the quiet moment being the close */
            else if (!strcmp(key, "open") && args[2].v.i32 == 0 && a->depth == 0 && !a->parked)
                mem_trim_log(a);
        }
    }
    return K_OK;
}

/* Remove a loaded NB module: unregister it from the kernel and free its
 * runtime. The slot is left empty for reuse. */
int shell_unload(shell_t* sh, const char* name) {
    app_t* a = find_app_by_name(sh, name);
    if (!a) return -1;
    /* Refused while it runs on another core or calls wait for it. */
    if (kernel_unregister_module(sh->k, name) == K_ERR_NOT_READY) return -1;
#ifdef NEOS_MEM_TRACE
    mt_scan(a);
#endif
    if (a->rt) nb_runtime_free(a->rt);
    if (a->bc) nb_bytecode_free(a->bc);
    if (a->mod) nb_free(a->mod);
    for (int i = 0; i < a->n_fn_names; i++) free(a->fn_names[i]);
    free(a->fn_names);
    for (int i = 0; i < a->n_extern_ctxs; i++) {
        extern_ctx* ec = (extern_ctx*)a->extern_ctxs[i];
        if (ec) { free((void*)ec->mod); free((void*)ec->fn); free(ec); }
    }
    free(a->extern_ctxs);
    free(a->init_fn);
    free(a->src);
    for (int i = 0; i < a->n_blk; i++) free(a->blk[i].text);
    c10_free(a);
    free(a->idx_ex);
    free(a->name);
    memset(a, 0, sizeof(app_t));
    /* a module left: something changed (the desktop looks then) */
    g_dirty_seq++;
    return 0;
}

/* host_power(op) -> i32
 * 1 restarts the board, 2 halts it. Every changed module is saved to
 * the card first. Does not return for a valid op; -1 otherwise. */
static int hs_power(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    int op = (n_args == 1) ? args[0].v.i32 : 0;
    if (op == 1 || op == 2) {
        int wrote = shell_cas10_flush((shell_t*)user);
        printf("[power] %s (%d module%s saved)\n", op == 1 ? "restart" : "halt",
               wrote, wrote == 1 ? "" : "s");
        if (op == 1) arch_restart(); else arch_halt();
    }
    if (result) { result->t = WT_I32; result->v.i32 = -1; }
    return K_OK;
}

/* host_mem_copy(dst, src, n) -> i32
 * Copy n bytes within the caller's own memory (the areas may overlap).
 * Returns n, or -1 if either area is outside the memory. */
static int hs_mem_copy(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user;
    int32_t rv = -1;
    if (n_args == 3 && g_primary_rt && args[2].v.i32 >= 0) {
        uint32_t dst = (uint32_t)args[0].v.i32, src = (uint32_t)args[1].v.i32;
        uint32_t n = (uint32_t)args[2].v.i32;
        size_t size = nb_runtime_mem_size(g_primary_rt);
        if ((uint64_t)dst + n <= size && (uint64_t)src + n <= size) {
            uint8_t chunk[512];
            int back = dst > src;           /* overlapping upwards: from the end */
            uint32_t done = 0;
            rv = (int32_t)n;
            while (done < n) {
                uint32_t k = n - done < sizeof chunk ? n - done : (uint32_t)sizeof chunk;
                uint32_t at = back ? n - done - k : done;
                size_t got = 0;
                if (nb_runtime_mem_read(g_primary_rt, src + at, chunk, k, &got) != 0 || got != k
                    || nb_runtime_mem_write(g_primary_rt, dst + at, chunk, k) != 0) { rv = -1; break; }
                done += k;
            }
        }
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

/* host_mod_unload(name_addr) -> i32
 * Unload a module: 0 done, -1 refused (its header says `unload: no`, or
 * it is the caller), -2 no such module. Its changes are saved first; its
 * file stays on the card, so it is loaded again at the next boot. A
 * module the session cannot do without says so in its own header:
 *     // unload: no */
static int hs_mod_unload(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    char mod[64];
    int32_t rv = -2;
    if (n_args == 1 && read_caller_str((uint32_t)args[0].v.i32, mod, sizeof(mod)) == 0) {
        app_t* a = find_app_by_name(sh, mod);
        if (a) {
            char v[16];
            rv = a->rt == g_primary_rt ? -1 : 0;
            if (a->src && is_system(sh, a->name) && header_value(a->src, "unload", v, sizeof v) && !strcmp(v, "no"))
                rv = -1;
            if (rv == 0) {
                shell_cas10_flush(sh);
                rv = shell_unload(sh, mod) == 0 ? 0 : -2;
            }
        }
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

static app_t* running_app(shell_t* sh);
static void hw_refuse(app_t* a, const char* what, uint32_t v);

/* ─── Domains (kernel.h): who can see whose functions ─────────────────
 * A domain is a 32-bit number (an i32 in NB: the same bits, it may read
 * negative). 0 is nobody: no function but its own module's. The system's
 * number is random, new every boot, and never handed to a module.
 * host_domain_new() -> i32: a new domain's number (never 0, -1, -2 or
 *   the system's; new every boot). 0 if the caller is not the system.
 * host_mod_domain(name, d) -> i32: put module `name` in domain d (a
 *   number from host_domain_new, or 0: nobody). The system's domain is
 *   reached only by host_mod_trust. 0 done; -11 refused (the caller is
 *   not the system); -2 bad arguments or no such module.
 * host_mod_domain_of(name) -> i32: its domain; -2 for the system (its
 *   number is not handed out), 0 nobody, -1 no such module.
 * host_fn_share(fn, d) -> i32: let domain d call the system function fn
 *   (d -2: every domain but nobody; -1: none again). 0 done, -11
 *   refused, -2 no such system function or d 0, -4 shared with too many
 *   domains already.
 * Only the system can make domains, move modules or share: a module in
 * another domain cannot even see these functions. */
static int hs_domain_new(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    (void)args; (void)n_args;
    uint32_t d = kernel_new_domain(sh->k);
    if (d) printf("[domain] new domain %08x (%d)\n", (unsigned)d, (int32_t)d);
    if (result) { result->t = WT_I32; result->v.i32 = (int32_t)d; }
    return K_OK;
}
static int hs_mod_domain(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    char mod[64];
    int32_t rv = -2;
    if (n_args == 2 && read_caller_str((uint32_t)args[0].v.i32, mod, sizeof(mod)) == 0) {
        uint32_t d = (uint32_t)args[1].v.i32;
        int rc = kernel_set_domain(sh->k, mod, d);
        rv = rc == K_OK ? 0 : rc == K_ERR_REFUSED ? K_ERR_REFUSED : -2;
        if (rc == K_OK) printf("[domain] %s is now in domain %08x\n", mod, (unsigned)d);
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}
static int hs_mod_domain_of(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    char mod[64];
    int32_t rv = -1;
    if (n_args == 1 && read_caller_str((uint32_t)args[0].v.i32, mod, sizeof(mod)) == 0) {
        uint32_t d = kernel_domain(sh->k, mod);
        /* the system's number is never handed out: -2 stands for it */
        rv = d == K_DOMAIN_NONE ? -1 : d == kernel_system_domain(sh->k) ? -2 : (int32_t)d;
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}
static int hs_fn_share(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    char fn[64], mod[64];
    int32_t rv = -2;
    if (n_args == 2 && read_caller_str((uint32_t)args[0].v.i32, fn, sizeof(fn)) == 0 &&
        kernel_provider(sh->k, fn, mod, sizeof mod) == 1 &&
        kernel_domain(sh->k, mod) == kernel_system_domain(sh->k)) {
        int rc = kernel_share(sh->k, mod, fn, (uint32_t)args[1].v.i32);
        rv = rc == K_OK ? 0 : rc == K_ERR_REFUSED ? K_ERR_REFUSED : rc == K_ERR_OOM ? -4 : -2;
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

/* host_mod_trust(name) -> i32: a module from elsewhere (its file in
 * FOREIGN) is made part of the system: its file moves to MODULES and it
 * is put in domain 0. The person's explicit act (in the terminal, or a
 * window's button); a module outside the system domain cannot see this
 * function, so nothing promotes itself. 0 done, 1 it was already a
 * system module, -2 no such module, -3 the file could not be moved. */
static int hs_mod_trust(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    char mod[64];
    int32_t rv = -2;
    app_t* a = NULL;
    /* only the system may trust a module: the file moves before the
     * domain does, so the check must come first */
    if (!kernel_caller_is_system(sh->k)) {
        if (result) { result->t = WT_I32; result->v.i32 = K_ERR_REFUSED; }
        return K_OK;
    }
    if (n_args == 1 && read_caller_str((uint32_t)args[0].v.i32, mod, sizeof(mod)) == 0)
        a = find_app_by_name(sh, mod);
    if (a && strcmp(app_dir(a), FOREIGN_DIR) != 0) rv = 1;
    else if (a) {
        rv = -3;
        char old[13];
        snprintf(old, sizeof old, "%s", a->fname);
        /* saved into MODULES under a free name, then the old file goes */
        a->dir = CARD_DIR;
        a->fname[0] = 0;
        a->c10_dirty = 1;
        if (sh->card && shell_cas10_flush(sh) >= 0 && a->fname[0] &&
            fat_exists(sh->card, CARD_DIR, a->fname)) {
            if (old[0]) fat_delete(sh->card, FOREIGN_DIR, old);
            kernel_set_domain(sh->k, mod, kernel_system_domain(sh->k));
            printf("[domain] %s trusted: now MODULES/%s, the system domain\n", mod, a->fname);
            g_dirty_seq++;
            rv = 0;
        } else {
            a->dir = FOREIGN_DIR;
            snprintf(a->fname, sizeof a->fname, "%s", old);
        }
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

/* host_mod_delete(name_addr) -> i32
 * Unload a module and delete its file from the card, for good. Allowed
 * only for a module whose header's category is listed in the calling
 * module's own footer, `may_delete: folder` (the folder module deletes
 * folders, nothing else), never for the caller itself or a module the
 * system keeps (unload: no). 0 done, -1 refused, -2 no such module. */
static int hs_mod_delete(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    char mod[64], cat[24] = "", v[16];
    int32_t rv = -2;
    app_t* me = running_app(sh);
    if (n_args == 1 && read_caller_str((uint32_t)args[0].v.i32, mod, sizeof(mod)) == 0) {
        app_t* a = find_app_by_name(sh, mod);
        if (a) {
            rv = -1;
            if (a->src) header_value(a->src, "category", cat, sizeof cat);
            const char* allow = me ? cas10_get(me, "may_delete") : NULL;
            int ok = a != me && cat[0] && allow;
            if (ok) {
                /* the category must be one of the words listed */
                const char* p = strstr(allow, cat);
                size_t cl = strlen(cat);
                ok = 0;
                while (p) {
                    if ((p == allow || p[-1] == ' ') && (p[cl] == 0 || p[cl] == ' ')) { ok = 1; break; }
                    p = strstr(p + 1, cat);
                }
            }
            if (ok && a->src && is_system(sh, a->name) && header_value(a->src, "unload", v, sizeof v) && !strcmp(v, "no")) ok = 0;
            if (ok) {
                char fname[13];
                const char* dir = app_dir(a);
                snprintf(fname, sizeof fname, "%s", a->fname);
                shell_cas10_flush(sh);
                rv = shell_unload(sh, mod) == 0 ? 0 : -1;
                if (rv == 0 && fname[0] && sh->card) fat_delete(sh->card, dir, fname);
                g_dirty_seq++;
            } else {
                hw_refuse(me, "delete of a module of category", 0);
            }
        }
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

/* host_load_last(what, dst, max) -> i32: about the last load from
 * source (host_load_source): what 0 the module's name, 1 the message
 * (why it failed, or that it loaded), 2 the NB text. Its length; it is
 * cut to max-1 bytes and NUL-terminated. */
static int hs_load_last(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user;
    int32_t rv = -1;
    if (n_args == 3 && args[2].v.i32 > 0) {
        const char* t = args[0].v.i32 == 0 ? g_load_name
                      : args[0].v.i32 == 1 ? g_load_msg
                      : args[0].v.i32 == 2 ? g_load_nb : NULL;
        if (t) {
            size_t l = strlen(t), max = (size_t)args[2].v.i32;
            if (l > max - 1) l = max - 1;
            if (g_primary_rt &&
                nb_runtime_mem_write(g_primary_rt, (uint32_t)args[1].v.i32, (const uint8_t*)t, l) == 0 &&
                nb_runtime_mem_write(g_primary_rt, (uint32_t)args[1].v.i32 + (uint32_t)l, (const uint8_t*)"", 1) == 0)
                rv = (int32_t)l;
        }
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

/* host_hw_watchdog(seconds) -> i32: arm the hardware watchdog (1..15
 * seconds; the Pi restarts if the boot loop stops for that long), 0
 * disarm. Returns the seconds now set. */
static int hs_hw_watchdog(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user;
    int sec = n_args == 1 ? args[0].v.i32 : 0;
    if (sec < 0) sec = 0;
    if (sec > 15) sec = 15;
    arch_watchdog(sec);
    printf("[watchdog] hardware %s", sec ? "armed: " : "off\n");
    if (sec) printf("%d s\n", sec);
    if (result) { result->t = WT_I32; result->v.i32 = sec; }
    return K_OK;
}

/* host_usb_device(index, dst_addr, max) -> i32
 * One line of text for the index-th attached USB device,
 * "kind<TAB>vendor:product"; returns its length, -1 past the end. */
static int hs_usb_device(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user;
    int32_t rv = -1;
    char line[48];
    if (n_args == 3 && pi_usb_describe(args[0].v.i32, line, sizeof(line)) >= 0)
        rv = write_caller_str((uint32_t)args[1].v.i32, args[2].v.i32, line);
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

/* host_card_stat(which) -> i32
 * The SD card: 0 the FAT type of its volume (16 or 32; 0 if no card),
 * 1 the size of that volume in MB. */
static int hs_card_stat(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    int32_t rv = 0;
    if (n_args == 1 && sh->card) {
        if (args[0].v.i32 == 0) rv = sh->card->bits;
        if (args[0].v.i32 == 1)
            rv = (int32_t)((uint64_t)sh->card->n_clusters * sh->card->spc / 2048);
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

/* ─── The serial line, for a module that talks over it ─────────────
 * host_serial_raw(on): while on, the console leaves the bytes that come
 * in on the serial line alone (they are not keys), so a module can read
 * them; host_serial_write(buf, n) sends n bytes as they are;
 * host_serial_read(out, max) -> how many bytes were waiting (0: none),
 * never waits. The relay module carries network requests this way. */
int g_serial_raw;
__attribute__((weak)) int neos_net_register(kernel_t* k, void* sh) { (void)k; (void)sh; return 0; }
__attribute__((weak)) int uart_try_getc(void) { return -1; }
__attribute__((weak)) void uart_write_raw(const void* p, int n) { (void)p; (void)n; }

static int hs_serial_raw(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user;
    if (n_args == 1) g_serial_raw = args[0].v.i32 != 0;
    if (result) { result->t = WT_I32; result->v.i32 = g_serial_raw; }
    return K_OK;
}
static int hs_serial_write(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user;
    int32_t rv = -1;
    if (n_args == 2 && args[1].v.i32 >= 0 && g_primary_rt) {
        uint8_t t[512];
        uint32_t a = (uint32_t)args[0].v.i32;
        int n = args[1].v.i32, done = 0;
        while (done < n) {
            size_t k = (size_t)(n - done) < sizeof t ? (size_t)(n - done) : sizeof t, got = 0;
            if (nb_runtime_mem_read(g_primary_rt, a + (uint32_t)done, t, k, &got) != 0 || got == 0) break;
            uart_write_raw(t, (int)got);
            done += (int)got;
        }
        rv = done;
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}
static int hs_serial_read(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)user;
    int32_t rv = -1;
    if (n_args == 2 && args[1].v.i32 >= 0 && g_primary_rt) {
        uint8_t t[512];
        int max = args[1].v.i32 < (int)sizeof t ? args[1].v.i32 : (int)sizeof t, n = 0, c;
        while (n < max && (c = uart_try_getc()) >= 0) t[n++] = (uint8_t)c;
        rv = n;
        if (n && nb_runtime_mem_write(g_primary_rt, (uint32_t)args[0].v.i32, t, (size_t)n) != 0) rv = -1;
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

/* ─── Drivers as modules: registers and the firmware ────────────────
 * A module may touch hardware only where its own footer says:
 *   mmio: START END [START END ...]   hex byte ranges it may read and
 *                                     write, 32 bits at a time
 *   fw_tags: TAG [TAG ...]            hex firmware property tags it may
 *                                     send through the mailbox
 * and only inside the peripherals (0x3F000000-0x400FFFFF), never RAM.
 * The module is the one running (its memory is g_primary_rt). Anything
 * else is refused: a read gives 0, and the first refusals are logged. */
static int g_hw_refused;

/* the hardware is there only on the Pi; the host build (the tests) reads 0 */
#if defined(__aarch64__)
#define HW_DMB() __asm__ volatile ("dmb sy" ::: "memory")
#define HW_RD(a) (*(volatile uint32_t*)(uintptr_t)(a))
#define HW_WR(a, v) (*(volatile uint32_t*)(uintptr_t)(a) = (v))
#else
#define HW_DMB() ((void)0)
#define HW_RD(a) ((void)(a), 0u)
#define HW_WR(a, v) ((void)(a), (void)(v))
#endif

static app_t* running_app(shell_t* sh) {
    return g_primary_rt ? find_app_by_runtime(sh, g_primary_rt) : NULL;
}

static void hw_refuse(app_t* a, const char* what, uint32_t v) {
    if (g_hw_refused++ < 8)
        printf("[hw] %s: %s 0x%08x refused (not in its footer)\n",
               a && a->name ? a->name : "?", what, (unsigned)v);
}

/* 1 if the footer key holds v in one of its START END ranges (ranges
 * 1) or v itself among its values (ranges 0) */
static int hw_listed(app_t* a, const char* key, uint32_t v, int ranges) {
    const char* p = a ? cas10_get(a, key) : NULL;
    while (p && *p) {
        char* e;
        unsigned long lo = strtoul(p, &e, 16);
        if (e == p) break;
        p = e;
        if (!ranges) {
            if (lo == v) return 1;
            continue;
        }
        unsigned long hi = strtoul(p, &e, 16);
        if (e == p) break;
        p = e;
        if (v >= lo && (unsigned long)v + 4 <= hi) return 1;
    }
    return 0;
}

static int hw_addr_ok(app_t* a, uint32_t addr) {
    return (addr & 3) == 0 && addr >= 0x3F000000u && addr < 0x40100000u &&
           hw_listed(a, "mmio", addr, 1);
}

/* host_mmio_read(addr) -> i32: a 32-bit register, if the footer allows */
static int hs_mmio_read(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    int32_t rv = 0;
    app_t* a = running_app(sh);
    uint32_t addr = n_args == 1 ? (uint32_t)args[0].v.i32 : 0;
    if (n_args == 1 && hw_addr_ok(a, addr)) {
        HW_DMB();
        rv = (int32_t)HW_RD(addr);
        HW_DMB();
    } else {
        hw_refuse(a, "read", addr);
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

/* host_mmio_write(addr, value): a 32-bit register, if the footer allows */
static int hs_mmio_write(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    (void)result;
    shell_t* sh = (shell_t*)user;
    app_t* a = running_app(sh);
    uint32_t addr = n_args == 2 ? (uint32_t)args[0].v.i32 : 0;
    if (n_args == 2 && hw_addr_ok(a, addr)) {
        HW_DMB();
        HW_WR(addr, (uint32_t)args[1].v.i32);
        HW_DMB();
    } else {
        hw_refuse(a, "write", addr);
    }
    return K_OK;
}

/* host_fw_prop(tag, buf_addr, words) -> i32
 * One firmware property tag through the mailbox: `words` 32-bit values
 * at buf_addr in the caller's memory go as the request, and the reply
 * comes back in the same place. Returns the reply's length in bytes, -1
 * if the firmware did not answer, -2 if refused (tag not in fw_tags). */
static int hs_fw_prop(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    int32_t rv = -2;
    app_t* a = running_app(sh);
    uint32_t tag = n_args == 3 ? (uint32_t)args[0].v.i32 : 0;
    int words = n_args == 3 ? args[2].v.i32 : 0;
    if (n_args != 3 || words < 1 || words > 32 || !hw_listed(a, "fw_tags", tag, 0)) {
        hw_refuse(a, "firmware tag", tag);
    } else {
        static volatile uint32_t __attribute__((aligned(16))) m[40];
        uint32_t req[32];
        size_t got = 0;
        rv = -1;
        if (nb_runtime_mem_read(g_primary_rt, (uint32_t)args[1].v.i32, (uint8_t*)req,
                                (size_t)words * 4, &got) == 0 && got == (size_t)words * 4) {
            m[0] = (uint32_t)(6 + words) * 4;
            m[1] = 0;
            m[2] = tag;
            m[3] = (uint32_t)words * 4;
            m[4] = 0;
            for (int i = 0; i < words; i++) m[5 + i] = req[i];
            m[5 + words] = 0;
            if (mbox_call(m) == 0 && (m[4] & 0x80000000u)) {
                for (int i = 0; i < words; i++) req[i] = m[5 + i];
                nb_runtime_mem_write(g_primary_rt, (uint32_t)args[1].v.i32, (const uint8_t*)req,
                                     (size_t)words * 4);
                rv = (int32_t)(m[4] & 0x7FFFFFFFu);
            }
        }
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

/* host_card_test(dst, max) -> i32
 * Tries the SDHOST controller on the card without changing anything on
 * it, and hands the card back to EMMC: reads sectors through EMMC first,
 * then the same ones through SDHOST, one at a time and many at once,
 * and compares; then EMMC again. Nothing is written, and nothing is saved
 * while it runs. The report, one line per step, goes to dst (its length
 * is returned). Allowed for a module whose footer's mmio lists SDHOST
 * (3F202000). Returns -2 if refused, -1 if there is no card. */
#if defined(__aarch64__)
static uint64_t ct_us(void) {
    uint64_t c, f;
    __asm__ volatile ("mrs %0, cntpct_el0" : "=r"(c));
    __asm__ volatile ("mrs %0, cntfrq_el0" : "=r"(f));
    return f ? c * 1000000ull / f : 0;
}
#else
static uint64_t ct_us(void) { return 0; }
#endif

static uint32_t ct_fnv(const uint8_t* p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

#define CT_N 64        /* sectors in one multi-sector read */
#define CT_BIG 32      /* reads of CT_N for the speed test: 1 MB */
static int hs_card_test(void* user, const wasm_val* args, int n_args, wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    static char rep[4096];
    static uint8_t a[CT_N * 512], b[CT_N * 512], pat[8 * 512];
    int wrote = 0;
    static uint32_t big_s[CT_BIG], big_e[CT_BIG];
    int32_t rv = -2;
    size_t L = 0;
    rep[0] = 0;
#define SAY(...) do { if (L < sizeof rep) L += (size_t)snprintf(rep + L, sizeof rep - L, __VA_ARGS__); } while (0)
    app_t* me = running_app(sh);
    fat_fs* fs = (fat_fs*)sh->card;
    if (n_args != 2 || !hw_listed(me, "mmio", 0x3F202000u, 1)) {
        hw_refuse(me, "card test", 0x3F202000u);
        goto out;
    }
    rv = -1;
    if (!fs || !fs->dev) { SAY("no card\n"); goto out; }
    /* the test borrows the card from EMMC; booted through SDHOST
     * already (GPIO 48 in ALT0) there is nothing to try, and handing the
     * card to EMMC afterwards would take it from where it runs */
    if (((HW_RD(0x3F200010u) >> 24) & 7) == 4) {
        SAY("the card already runs on SDHOST (it booted so): nothing to test\n");
        rv = 0;
        goto out;
    }
    pi_block_dev* emmc = fs->dev;
    uint32_t spots[4] = { 0, fs->part_lba, fs->fat_lba, fs->data_lba };
    const char* spot_name[4] = { "MBR", "boot sector", "FAT", "first data" };
    uint32_t ref[4];
    SAY("card test: SDHOST reads, and writes into a free cluster only; the card goes back to EMMC after\n");
    /* 1 what EMMC reads */
    for (int i = 0; i < 4; i++) {
        if (emmc->read(emmc->ctx, spots[i], 1, a) != 0) { SAY("EMMC read of %s failed: stop\n", spot_name[i]); goto out; }
        ref[i] = ct_fnv(a, 512);
    }
    if (emmc->read(emmc->ctx, fs->data_lba, CT_N, a) != 0) { SAY("EMMC read of 64 sectors failed: stop\n"); goto out; }
    uint64_t t0 = ct_us();
    for (int i = 0; i < CT_BIG; i++) {
        if (emmc->read(emmc->ctx, fs->data_lba + (uint32_t)(i * CT_N), CT_N, b) != 0) { SAY("EMMC 1 MB read failed at %d: stop\n", i); goto out; }
        big_e[i] = ct_fnv(b, sizeof b);
    }
    uint64_t te = ct_us() - t0;
    SAY("EMMC: reference read, 1 MB in %u ms\n", (unsigned)(te / 1000));
    /* a free cluster (no file uses it) for the write test: found in the
     * FAT, far from the start; nothing else allocates while the test
     * runs, since saving is paused */
    uint32_t wlba = 0, wn = fs->spc > 8 ? 8 : fs->spc;
    {
        uint32_t per = fs->bits == 32 ? 128 : 256;
        for (uint32_t fsec = fs->fat_sectors / 2; fsec < fs->fat_sectors && !wlba; fsec++) {
            if (emmc->read(emmc->ctx, fs->fat_lba + fsec, 1, b) != 0) break;
            for (uint32_t e = 0; e < per; e++) {
                uint32_t v = fs->bits == 32 ? (((uint32_t*)b)[e] & 0x0FFFFFFF) : ((uint16_t*)b)[e];
                uint32_t cl = fsec * per + e;
                if (v == 0 && cl >= 2 && cl < fs->n_clusters + 2) {
                    wlba = fs->data_lba + (cl - 2) * fs->spc;
                    break;
                }
            }
        }
    }
    if (wlba) SAY("free cluster for the write test at sector %u (%u sectors)\n", (unsigned)wlba, (unsigned)wn);
    else SAY("no free cluster found: the write test is skipped\n");

    /* 2 the card on SDHOST */
    g_card_lent = 1;
    pi_block_dev sd;
    memset(&sd, 0, sizeof sd);
    t0 = ct_us();
    int rc = pi_block_init_sdhost(&sd);
    SAY("SDHOST set-up: %s in %u ms, %u MB\n", rc == 0 ? "ok" : "FAILED",
        (unsigned)((ct_us() - t0) / 1000), (unsigned)(sd.total_blocks / 2048));
    if (rc == 0) {
        uint32_t core = 0, sdhz = 0;
        int fwd = 0;
        pi_sdhost_clock_info(&core, &fwd, &sdhz);
        SAY("  core clock %u MHz, card clock %u kHz, divider set by %s\n",
            (unsigned)(core / 1000000), (unsigned)(sdhz / 1000), fwd ? "the firmware" : "NEos");
        int bad = 0;
        for (int i = 0; i < 4; i++) {
            int r = sd.read(sd.ctx, spots[i], 1, b);
            uint32_t h = r == 0 ? ct_fnv(b, 512) : 0;
            SAY("  one sector, %s: %s\n", spot_name[i], r ? "read FAILED" : h == ref[i] ? "same" : "DIFFERENT");
            bad += r || h != ref[i];
        }
        int r = sd.read(sd.ctx, fs->data_lba, CT_N, b);
        int same = r == 0 && !memcmp(a, b, sizeof a);
        int first = -1;
        for (int i = 0; r == 0 && !same && i < CT_N * 512; i++) if (a[i] != b[i]) { first = i; break; }
        if (first >= 0) SAY("  64 sectors at once: DIFFERENT from byte %d (sector %d)\n", first, first / 512);
        else SAY("  64 sectors at once: %s\n", r ? "read FAILED" : "same");
        bad += !same;
        int fails = 0, diffs = 0;
        t0 = ct_us();
        for (int i = 0; i < CT_BIG; i++) {
            if (sd.read(sd.ctx, fs->data_lba + (uint32_t)(i * CT_N), CT_N, b) != 0) { fails++; big_s[i] = 0; continue; }
            big_s[i] = ct_fnv(b, sizeof b);
            if (big_s[i] != big_e[i]) diffs++;
        }
        uint64_t ts = ct_us() - t0;
        SAY("  1 MB in %u ms: %d of %d reads failed, %d different\n",
            (unsigned)(ts / 1000), fails, CT_BIG, diffs);
        bad += fails + diffs;
        SAY("SDHOST reading: %s\n", bad ? "PROBLEMS (above)" : "all the same as EMMC");
        if (wlba && !bad) {
            /* a pattern no sector holds by chance */
            for (uint32_t i = 0; i < wn * 512; i++) a[i] = (uint8_t)(i * 7 + (i >> 9) * 31 + 0x5A);
            int w1 = sd.write(sd.ctx, wlba, 1, a);
            int r1 = sd.read(sd.ctx, wlba, 1, b);
            SAY("  write one sector: %s\n", w1 ? "write FAILED" : r1 ? "read back FAILED" :
                memcmp(a, b, 512) ? "read back DIFFERENT" : "reads back the same");
            for (uint32_t i = 0; i < wn * 512; i++) a[i] = (uint8_t)(i * 13 + (i >> 9) * 57 + 0xA5);
            t0 = ct_us();
            int wm = sd.write(sd.ctx, wlba, wn, a);
            uint64_t tw = ct_us() - t0;
            int rm = sd.read(sd.ctx, wlba, wn, b);
            memcpy(pat, a, wn * 512);
            wrote = !wm;
            SAY("  write %u sectors at once (%u ms): %s\n", (unsigned)wn, (unsigned)(tw / 1000),
                wm ? "write FAILED" : rm ? "read back FAILED" :
                memcmp(a, b, wn * 512) ? "read back DIFFERENT" : "reads back the same");
        }
    }

    /* 3 back to EMMC */
    t0 = ct_us();
    /* the card was last talked to by SDHOST: give it a few tries */
    int tries = 0;
    {
        /* power the card off and on (firmware: device 0, the SD card),
         * so it starts from idle whatever SDHOST left it in */
        static volatile uint32_t __attribute__((aligned(16))) m[8];
        m[0] = 8 * 4; m[1] = 0; m[2] = 0x00028001; m[3] = 8; m[4] = 0;
        m[5] = 0; m[6] = 2; m[7] = 0;            /* off, wait */
        mbox_call(m);
        uint64_t w = ct_us(); while (ct_us() - w < 100000) {}
    }
    do {
        if (tries) { uint64_t w = ct_us(); while (ct_us() - w < 50000) {} }
        rc = pi_block_init_emmc(emmc);
    } while (rc != 0 && ++tries < 5);
    SAY("EMMC set-up again: %s after %d tries\n", rc == 0 ? "ok" : "FAILED", tries + (rc == 0));
    int back = rc == 0 && emmc->read(emmc->ctx, 0, 1, a) == 0 && ct_fnv(a, 512) == ref[0] &&
               emmc->read(emmc->ctx, fs->data_lba + CT_N, CT_N, b) == 0 && ct_fnv(b, sizeof b) == big_e[1];
    if (back && wrote) {
        int r = emmc->read(emmc->ctx, wlba, wn, b);
        SAY("  EMMC reads what SDHOST wrote: %s\n", r ? "read FAILED" :
            memcmp(pat, b, wn * 512) ? "DIFFERENT (the write did not reach the card)" : "yes, the same");
    }
    /* if EMMC did not take the card back, saving stays off until restart */
    g_card_lent = back ? 0 : 1;
    SAY("back on EMMC: %s (%u ms)\n", back ? "ok, reads as before" : "FAILED: saving is off; restart NEos",
        (unsigned)((ct_us() - t0) / 1000));
    rv = 0;
out:
#undef SAY
    if (n_args == 2 && args[1].v.i32 > 0) {
        int w = write_caller_str((uint32_t)args[0].v.i32, args[1].v.i32, rep);
        if (rv >= 0) rv = w;
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

/* Call the init function of every module that has not been initialised
 * yet. Safe to call again after loading more modules. */
int shell_init_modules(shell_t* sh) {
    int n = 0;
    for (int i = 0; i < sh->n_apps; i++) {
        if (!(*sh->apps[i]).name || (*sh->apps[i]).inited) continue;
        (*sh->apps[i]).inited = 1;
        /* The register module hands the new module its parameters. The
         * name is copied into register's memory for the call. */
        {
            char nm[64];
            snprintf(nm, sizeof nm, "%s", (*sh->apps[i]).name);
            char reg[64];
            one_str o = { reg, nm };
            wasm_val arg = { .t = WT_I32, .v.i32 = 0 };
            if (kernel_provider(sh->k, "register_module", reg, sizeof reg) == 1)
                kernel_call_prep(sh->k, reg, "register_module", &arg, 1, NULL,
                                 one_str_prep, &o);
        }
        if (!(*sh->apps[i]).init_fn) continue;
        /* parked: its init runs when it is woken (app_wake) */
        if ((*sh->apps[i]).parked) continue;
        /* Not a system module: nothing of it runs until something calls
         * it (the desktop, once the person opens it); its init then runs
         * first (shell_wasm_invoker). */
        if (!is_system(sh, (*sh->apps[i]).name)) { (*sh->apps[i]).init_held = 1; continue; }
        /* Copy the names: the call may load modules and move the table. */
        char mod[64], fn[64];
        snprintf(mod, sizeof(mod), "%s", (*sh->apps[i]).name);
        snprintf(fn,  sizeof(fn),  "%s", (*sh->apps[i]).init_fn);
        int rc = shell_call(sh, mod, fn, NULL, 0, NULL);
        if (rc != K_OK)
            fprintf(stderr, "shell: %s.%s failed: %s\n", mod, fn,
                    kernel_strerror(rc));
        n++;
        boot_tick();
    }
    /* what the inits held but do not use goes back (the room kept above
     * a module that grew a little at a time) */
    for (int i = 0; i < sh->n_apps; i++) {
        app_t* a = sh->apps[i];
        if (a->name && a->rt && !a->parked && a->depth == 0) nb_runtime_mem_trim(a->rt);
    }
    /* the modules have started: the boot screen fades out (the first
     * time only; it does nothing once closed) */
    boot_close();
    return n;
}

/* Extract the `// name:` header value from NB source. */
static int source_module_name(const char* src, char* out, size_t max) {
    const char* p = strstr(src, "// name:");
    if (!p) return -1;
    p += 8;
    while (*p == ' ' || *p == '\t') p++;
    size_t n = 0;
    while (p[n] && p[n] != '\n' && p[n] != '\r' && p[n] != ' ' && n < max - 1) n++;
    if (n == 0) return -1;
    memcpy(out, p, n);
    out[n] = 0;
    return 0;
}

static void load_err(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_load_msg, sizeof g_load_msg, fmt, ap);
    va_end(ap);
    size_t l = strlen(g_load_msg);
    while (l && g_load_msg[l - 1] == '\n') g_load_msg[--l] = 0;
    fprintf(stderr, "shell: compile error: %s\n", g_load_msg);
}

/* An Opcode program's functions get its module's name in front (tick ->
 * sketch_tick), so two programs never export the same name: the kernel
 * refuses a function name two modules export. The compiler writes each
 * function as an `export func NAME` line and each call as `  call NAME`;
 * both are renamed for the program's own functions. Returns the length,
 * -1 if it does not fit. */
static int prefix_functions(const char* in, const char* pfx, char* out, size_t max) {
    char fns[64][48];
    int nf = 0;
    for (const char* p = in; (p = strstr(p, "export func ")) != NULL; ) {
        p += 12;
        size_t l = 0;
        while (p[l] && p[l] != ' ' && p[l] != '\n' && p[l] != '\r') l++;
        if (nf < 64 && l < 48) { memcpy(fns[nf], p, l); fns[nf][l] = 0; nf++; }
    }
    size_t o = 0, pl = strlen(pfx);
    const char* p = in;
    while (*p) {
        const char* e = strchr(p, '\n');
        size_t ll = e ? (size_t)(e - p) + 1 : strlen(p);
        const char* at = NULL;
        /* the compiler's own name line: the module's name is the first */
        if (!strncmp(p, "// name:", 8)) { p += ll; continue; }
        if (!strncmp(p, "export func ", 12)) at = p + 12;
        else {
            const char* q = p;
            while (*q == ' ' || *q == '\t') q++;
            if (!strncmp(q, "call ", 5)) {
                const char* n = q + 5;
                size_t l = 0;
                while (n[l] && n[l] != ' ' && n[l] != '\n' && n[l] != '\r') l++;
                for (int i = 0; i < nf; i++)
                    if (strlen(fns[i]) == l && !strncmp(fns[i], n, l)) { at = n; break; }
            }
        }
        size_t need = ll + (at ? pl + 1 : 0);
        if (o + need + 1 > max) return -1;
        if (at) {
            size_t h = (size_t)(at - p);
            memcpy(out + o, p, h); o += h;
            memcpy(out + o, pfx, pl); o += pl;
            out[o++] = '_';
            memcpy(out + o, at, ll - h); o += ll - h;
        } else {
            memcpy(out + o, p, ll); o += ll;
        }
        p += ll;
    }
    out[o] = 0;
    return (int)o;
}

/* NB text, rather than Opcode: it has a Cas9 header, an export, or a
 * line that is only `end` (Opcode has none of these). */
static int source_is_nb(const char* src) {
    if (strstr(src, "// cas9:") || strstr(src, "export func")) return 1;
    for (const char* p = src; (p = strstr(p, "end")) != NULL; p += 3) {
        const char* b = p;
        while (b > src && (b[-1] == ' ' || b[-1] == '\t')) b--;
        const char* e = p + 3;
        while (*e == ' ' || *e == '\t' || *e == '\r') e++;
        if ((b == src || b[-1] == '\n') && (*e == '\n' || *e == 0)) return 1;
    }
    return 0;
}

/* Opcode source is compiled by a module, not by the kernel: whichever
 * module provides oc_compile (with oc_input, oc_inmax, oc_errmsg and
 * oc_output), found through the kernel by those function names. The
 * source is copied into that module's memory, oc_compile is called, and
 * the NB text is copied back out. Returns the length of the NB text in
 * nb, or a negative number after reporting why not. */
static int32_t opcode_call(shell_t* sh, const char* fn,
                           const wasm_val* args, int n_args, int* failed) {
    wasm_val out = { .t = WT_I32, .v.i32 = 0 };
    char mod[64];
    int rc = kernel_provider(sh->k, fn, mod, sizeof mod) == 1
           ? shell_call(sh, mod, fn, args, n_args, &out) : K_ERR_NO_SUCH_FN;
    if (rc != K_OK) {
        load_err("%s failed: %s\n",
                fn, kernel_strerror(rc));
        *failed = 1;
    }
    return out.v.i32;
}

/* The module that provides fn (one only), looked up again each time: a
 * call may load modules and move the table. */
static app_t* provider_app(shell_t* sh, const char* fn) {
    char mod[64];
    return kernel_provider(sh->k, fn, mod, sizeof mod) == 1 ? find_app_by_name(sh, mod) : NULL;
}

static int opcode_module_compile(shell_t* sh, const char* src,
                                 char* nb, size_t nb_max) {
    if (!provider_app(sh, "oc_compile")) {
        load_err("this is not NB text, and no "
                        "module provides oc_compile to compile Opcode\n");
        return -1;
    }
    int failed = 0;
    size_t len = strlen(src), got = 0;
    int32_t in_addr = opcode_call(sh, "oc_input", NULL, 0, &failed);
    int32_t in_max  = opcode_call(sh, "oc_inmax", NULL, 0, &failed);
    if (failed) return -1;
    if (in_max < 0 || len > (size_t)in_max) {
        load_err("source too long (%u bytes, "
                        "the compiler takes %d)\n", (unsigned)len, (int)in_max);
        return -1;
    }
    app_t* oc = provider_app(sh, "oc_input");
    if (!oc || nb_runtime_mem_write(oc->rt, (uint32_t)in_addr,
                                    (const uint8_t*)src, len) != 0) {
        /* the compiler woke with less memory than it asks (the device's
         * memory is full): say so, it is not the program's fault */
        if (oc && nb_runtime_mem_size(oc->rt) < (size_t)in_addr + len)
            load_err("the compiler has only %u KB of memory: the device's "
                     "memory is full (close windows, or fewer modules)\n",
                     (unsigned)(nb_runtime_mem_size(oc->rt) / 1024));
        else
            load_err("cannot hand the source to "
                        "the compiler\n");
        return -1;
    }
    wasm_val args[2] = { { .t = WT_I32, .v.i32 = in_addr },
                         { .t = WT_I32, .v.i32 = (int32_t)len } };
    int32_t n = opcode_call(sh, "oc_compile", args, 2, &failed);
    if (failed) return -1;
    if (n < 0) {
        char err[160] = "?";
        int32_t err_addr = opcode_call(sh, "oc_errmsg", NULL, 0, &failed);
        oc = provider_app(sh, "oc_errmsg");
        if (!failed && oc &&
            nb_runtime_mem_read(oc->rt, (uint32_t)err_addr, (uint8_t*)err,
                                sizeof(err) - 1, &got) == 0)
            err[got] = 0;
        load_err("%s\n", err[0] ? err : "?");
        return -2;
    }
    int32_t out_addr = opcode_call(sh, "oc_output", NULL, 0, &failed);
    oc = provider_app(sh, "oc_output");
    if (failed || !oc || (size_t)n >= nb_max ||
        nb_runtime_mem_read(oc->rt, (uint32_t)out_addr, (uint8_t*)nb,
                            (size_t)n, &got) != 0 || got != (size_t)n) {
        load_err("cannot read the NB text back "
                        "from the compiler\n");
        return -1;
    }
    nb[n] = 0;
    return n;
}

/* Load a module from source text and initialise it. NB source carries
 * its own name; anything else is Opcode, which the module providing
 * oc_compile compiles to NB, and is named userN. A module with the same name is
 * replaced. On success the module name is copied to name_out (if given). */
int shell_load_source(shell_t* sh, const char* src, char* name_out, size_t name_max) {
    static char nb_buf[131072];
    static int user_gen = 0;
    char name[64];
    const char* nb = src;
    g_load_msg[0] = 0;
    g_load_nb = "";
    int named = source_module_name(src, name, sizeof(name)) == 0;
    int is_opcode = 0;
    if (!source_is_nb(src)) {
        /* Opcode: named by its own `// name:` line, else userN */
        if (!named) snprintf(name, sizeof(name), "user%d", ++user_gen);
        snprintf(g_load_name, sizeof g_load_name, "%s", name);
        /* the NB text starts with the name, so the file it is saved in
         * loads under the same name next boot */
        static char raw[65536];
        /* the name, and the function the loader calls once (at boot too):
         * the globals, then the program's own init if it has one */
        /* `// key: value` lines at the top of the source are the
         * module's settings: category, description and version go in
         * its header, anything else (icon_show, icon_color, interval,
         * w, h ...) in its footer. */
        char head[512] = "", foot[1024] = "";
        int has_cat = 0, has_desc = 0, has_ival = 0, has_w = 0, has_h = 0;
        /* the footer lines, as key and value */
        static struct { char k[24]; char v[CAS10_VAL]; int used; } pl[32];
        int n_pl = 0;
        for (const char* p = src; p[0] == '/' && p[1] == '/'; ) {
            const char* e = strchr(p, '\n');
            size_t ll = e ? (size_t)(e - p) : strlen(p);
            const char* k = p + 2;
            while (*k == ' ') k++;
            size_t kl = 0;
            while ((k[kl] >= 'a' && k[kl] <= 'z') || k[kl] == '_' || (k[kl] >= '0' && k[kl] <= '9')) kl++;
            if (kl && k[kl] == ':' && k + kl < p + ll) {
                char line[200];
                snprintf(line, sizeof line, "%.*s", (int)(p + ll - p), p);
                char kk[32];
                snprintf(kk, sizeof kk, "%.*s", (int)kl, k);
                static const char* skip[] = { "name", "init", "memory", "public", "host", "tick",
                    "key", "click", "button", "decoder", "format", "cas9", "cas10", "unload",
                    "data", NULL };
                int sk = 0;
                for (int i = 0; skip[i]; i++) if (!strcmp(kk, skip[i])) sk = 1;
                int to_head = !strcmp(kk, "category") || !strcmp(kk, "description") ||
                              !strcmp(kk, "version");
                if (!strcmp(kk, "category")) has_cat = 1;
                if (!strcmp(kk, "description")) has_desc = 1;
                if (!strcmp(kk, "interval")) has_ival = 1;
                if (!strcmp(kk, "w")) has_w = 1;
                if (!strcmp(kk, "h")) has_h = 1;
                char* dst = to_head ? head : foot;
                size_t dl = strlen(dst), cap = to_head ? sizeof head : sizeof foot;
                if (!sk && dl + strlen(line) + 2 < cap)
                    snprintf(dst + dl, cap - dl, "%s\n", line);
                if (!sk && !to_head && kl < sizeof pl[0].k && n_pl < 32) {
                    const char* v = k + kl + 1;
                    while (*v == ' ') v++;
                    size_t vl = (size_t)(p + ll - v);
                    while (vl > 0 && (v[vl-1] == ' ' || v[vl-1] == '\r')) vl--;
                    if (vl < sizeof pl[0].v) {
                        int j = 0;
                        while (j < n_pl && strcmp(pl[j].k, kk)) j++;
                        if (j == n_pl) n_pl++;
                        snprintf(pl[j].k, sizeof pl[j].k, "%.23s", kk);
                        snprintf(pl[j].v, sizeof pl[j].v, "%.*s", (int)vl, v);
                        pl[j].used = 0;
                    }
                }
            }
            if (!e) break;
            p = e + 1;
        }
        int hl = snprintf(nb_buf, sizeof nb_buf, "// name: %s\n// init: %s__globals_init\n%s%s%s",
                          name, name, head,
                          has_cat ? "" : "// category: app\n",
                          has_desc ? "" : "// description: made in the forge (Opcode)\n");
        if (opcode_module_compile(sh, src, raw, sizeof raw) < 0)
            return -2;
        int nl = prefix_functions(raw, name, nb_buf + hl, sizeof(nb_buf) - (size_t)hl);
        char key[80];
        snprintf(key, sizeof key, "export func %s_init\n", name);
        if (nl >= 0 && strstr(nb_buf, key)) {
            /* init runs once: at the start of the first tick if there is
             * one (after the desktop has said the window's size, as
             * Opcode runs init once its canvas is there), else after the
             * globals */
            char tk[80];
            snprintf(tk, sizeof tk, "export func %s_tick\n", name);
            char* g;
            char ins[200];
            int il;
            if ((g = strstr(nb_buf, tk)) != NULL) {
                /* past the line and any params/locals/result declarations */
                char* e = g + strlen(tk);
                while (!strncmp(e, "  param ", 8) || !strncmp(e, "  local ", 8) ||
                       !strncmp(e, "param ", 6) || !strncmp(e, "local ", 6)) {
                    char* n = strchr(e, '\n');
                    if (!n) break;
                    e = n + 1;
                }
                il = snprintf(ins, sizeof ins,
                              "  global_get %s__ran\n  eqz\n  if\n  push 1\n  global_set %s__ran\n"
                              "  call %s_init\n  end\n", name, name, name);
                size_t tot = strlen(nb_buf);
                char gl[100];
                int gll = snprintf(gl, sizeof gl, "global %s__ran 0\n", name);
                if (tot + (size_t)il + (size_t)gll + 1 < sizeof nb_buf) {
                    memmove(e + il, e, tot - (size_t)(e - nb_buf) + 1);
                    memcpy(e, ins, (size_t)il);
                    /* the global goes before the first function */
                    char* f = strstr(nb_buf, "export func ");
                    tot = strlen(nb_buf);
                    memmove(f + gll, f, tot - (size_t)(f - nb_buf) + 1);
                    memcpy(f, gl, (size_t)gll);
                }
                g = NULL;
            } else {
                snprintf(key, sizeof key, "export func %s__globals_init", name);
                g = strstr(nb_buf, key);
            }
            char* e = g ? strstr(g, "\nend") : NULL;
            il = snprintf(ins, sizeof ins, "\n  call %s_init", name);
            size_t tot = strlen(nb_buf);
            if (e && tot + (size_t)il + 1 < sizeof nb_buf) {
                memmove(e + il, e, tot - (size_t)(e - nb_buf) + 1);
                memcpy(e, ins, (size_t)il);
            }
        }
        if (nl < 0) {
            load_err("%s: the NB text is too long", name);
            return -2;
        }
        /* a footer: its window is painted about 30 times a second while
         * it is open, as Opcode's canvas is (change it in winedit), and
         * is the size of a canvas, unless the program says. It is the
         * full set of shared parameters in their order, each the
         * program's value, else the forge's, else the default; then the
         * program's own. */
        {
            size_t t = strlen(nb_buf);
            if (g_n_shared == 0) {
                snprintf(nb_buf + t, sizeof nb_buf - t, "\n// cas10: 1\n%s%s%s%s",
                         has_ival ? "" : "// interval: 33\n",
                         has_w ? "" : "// w: 480\n", has_h ? "" : "// h: 360\n", foot);
            } else {
                static const char* forge[][2] = {
                    { "interval", "33" }, { "w", "480" }, { "h", "360" }, { NULL, NULL } };
                t += (size_t)snprintf(nb_buf + t, sizeof nb_buf - t, "\n// cas10: 1\n");
                for (int s = 0; s < g_n_shared && t < sizeof nb_buf; s++) {
                    const char* v = g_shared[s].val;
                    for (int f = 0; forge[f][0]; f++)
                        if (!strcmp(forge[f][0], g_shared[s].key)) v = forge[f][1];
                    for (int j = 0; j < n_pl; j++)
                        if (!strcmp(pl[j].k, g_shared[s].key)) { v = pl[j].v; pl[j].used = 1; }
                    t += (size_t)snprintf(nb_buf + t, sizeof nb_buf - t, "// %s: %s\n",
                                          g_shared[s].key, v);
                }
                for (int j = 0; j < n_pl && t < sizeof nb_buf; j++)
                    if (!pl[j].used)
                        t += (size_t)snprintf(nb_buf + t, sizeof nb_buf - t, "// %s: %s\n",
                                              pl[j].k, pl[j].v);
            }
            /* a temporary run says so, for the desktop (closing its
             * window unloads it) */
            if (g_load_temp) {
                t = strlen(nb_buf);
                snprintf(nb_buf + t, sizeof nb_buf - t, "// temp: 1\n");
            }
        }
        nb = nb_buf;
        is_opcode = 1;
    } else if (!named) {
        load_err("NB text needs a `// name:` line");
        return -1;
    }
    snprintf(g_load_name, sizeof g_load_name, "%s", name);
    g_load_nb = nb;
    char old_fname[13] = "";
    int old_foreign = 0;
    {
        app_t* old = find_app_by_name(sh, name);
        char v[16];
        /* Open for writing (the person, 2026-12-06: "user and claude and
         * ide full open for writing, assume user is there watching"): the
         * forge and the agent may replace any module, the system's too;
         * an allow once / all / never question may come later. Kept: a
         * module the system keeps (unload: no). */
        if (old && old->src && is_system(sh, name) && header_value(old->src, "unload", v, sizeof v) && !strcmp(v, "no")) {
            load_err("%s is a module the system keeps (unload: no); choose another name", name);
            return -3;
        }
        if (old) {
            snprintf(old_fname, sizeof(old_fname), "%s", old->fname);
            old_foreign = !strcmp(app_dir(old), FOREIGN_DIR);
            shell_unload(sh, name);
        }
    }
    if (shell_load_nb_source(sh, name, nb) != 0) {
        load_err("%s: the NB text did not load (serial says why)", name);
        return -1;
    }
    {
        /* New text: it gets a file of its own, so it is there next boot.
         * A module being replaced keeps the file it already had. */
        app_t* a = find_app_by_name(sh, name);
        if (a) {
            a->src_dirty = 1;
            g_dirty_seq++;
            snprintf(a->fname, sizeof(a->fname), "%s", old_fname);
            /* a temporary run is never written to the card */
            if (g_load_temp) { a->temp = 1; a->src_dirty = 0; }
            /* a program the forge saved fenced before (FOREIGN/) moves
             * to MODULES/ when saved again, its old file gone */
            else if (old_foreign && g_load_forge) {
                a->fname[0] = 0;
                if (sh->card && old_fname[0] && shell_cas10_flush(sh) >= 0 && a->fname[0])
                    fat_delete(sh->card, FOREIGN_DIR, old_fname);
            }
        }
    }
    shell_init_modules(sh);
    /* Older NB text from Opcode puts top-level initialisers in
     * _globals_init; Opcode compiled here names it in its header. */
    if (!is_opcode) shell_call(sh, name, "_globals_init", NULL, 0, NULL);
    if (name_out && name_max) snprintf(name_out, name_max, "%s", name);
    snprintf(g_load_msg, sizeof g_load_msg, "loaded %s: %u bytes of NB", name,
             (unsigned)strlen(nb));
    return 0;
}

/* host_load_source(src_addr, len) -> i32
 * Loads the source text at src_addr in the caller's memory as a new
 * module. Returns 0 on success, negative on failure. */
#define LOAD_SOURCE_MAX 65535
static int hs_load_source(void* user, const wasm_val* args, int n_args,
                          wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    int32_t rv = -1;
    /* not the last load's name and message (one at boot) if this fails */
    g_load_name[0] = 0;
    g_load_nb = "";
    if (n_args == 2 && args[1].v.i32 <= 0) load_err("nothing to load: the text is empty");
    else if (n_args == 2 && args[1].v.i32 > LOAD_SOURCE_MAX) load_err("the text is too long (64 KB at most)");
    /* the text only while it loads (a module sent to the watch can be
     * 64 KB; the IDE's are smaller) */
    char* src = NULL;
    if (n_args == 2 && g_primary_rt && args[1].v.i32 > 0 && args[1].v.i32 <= LOAD_SOURCE_MAX &&
        (src = malloc((size_t)args[1].v.i32 + 1)) == NULL) load_err("no memory for the text");
    if (src) {
        size_t got = 0;
        if (nb_runtime_mem_read(g_primary_rt, (uint32_t)args[0].v.i32,
                                (uint8_t*)src, (size_t)args[1].v.i32, &got) == 0) {
            src[got] = 0;
            /* Loading runs init code in other modules; keep the caller's
             * memory selected for when we return. */
            /* Trusted: only the person (keys, mouse, the serial cable) and
             * the agent they talk to reach the forge. A fenced module
             * cannot call host_load_source, the IDE's functions or write
             * its blocks, and nothing listens on the network. So what it
             * makes is the system's, saved in MODULES (checked 2026-11-29;
             * before, it was fenced until host_mod_trust). */
            nb_runtime* prev = g_primary_rt;
            g_load_forge = 1;
            rv = shell_load_source(sh, src, NULL, 0);
            g_load_forge = 0;
            g_primary_rt = prev;
        }
        free(src);
    }
    if (result) { result->t = WT_I32; result->v.i32 = rv; }
    return K_OK;
}

/* host_run_source(src_addr, len) -> i32: as host_load_source, but the
 * module is temporary: it is never written to the card, and its footer
 * says `temp: 1` (the desktop unloads it when its window closes). */
static int hs_run_source(void* user, const wasm_val* args, int n_args,
                         wasm_val* result) {
    g_load_temp = 1;
    int rc = hs_load_source(user, args, n_args, result);
    g_load_temp = 0;
    return rc;
}

/* host_replace_source(src_addr, len) -> i32: as host_load_source, and
 * the text may replace one of the system's modules (not one that says
 * unload: no). For a system module only: the agent's tool on the watch
 * (agentdo.nb) calls it after the person allowed the change. A general
 * mechanism: the next module that changes modules needs no kernel change. */
static int hs_replace_source(void* user, const wasm_val* args, int n_args,
                             wasm_val* result) {
    shell_t* sh = (shell_t*)user;
    if (!kernel_caller_is_system(sh->k)) {
        load_err("only a system module may replace modules");
        if (result) { result->t = WT_I32; result->v.i32 = -1; }
        return K_OK;
    }
    g_load_replace = 1;
    int rc = hs_load_source(user, args, n_args, result);
    g_load_replace = 0;
    return rc;
}

int shell_load_nb_file(shell_t* sh, const char* name, const char* path) {
    FILE* fp = fopen(path, "rb");
    if (!fp) return -1;
    fseek(fp, 0, SEEK_END);
    long n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (n < 0) { fclose(fp); return -1; }
    char* buf = malloc((size_t)n + 1);
    if (!buf) { fclose(fp); return -1; }
    size_t got = fread(buf, 1, (size_t)n, fp);
    buf[got] = 0;
    fclose(fp);
    int rc = shell_load_nb_source(sh, name, buf);
    free(buf);
    return rc;
}

/* ─── Create / tick / destroy ────────────────────────────────────── */

/* Memory-bridge callbacks — route to the first loaded app's memory by
 * default. This is crude but works for single-app setups; for multi-
 * app deployments, each driver would need a way to know which app's
 * memory to target. */

static int primary_mem_read(void* user, uint32_t addr, uint8_t* buf,
                            size_t max_len, size_t* out_len) {
    (void)user;
    if (!g_primary_rt) { if (out_len) *out_len = 0; return -1; }
    return nb_runtime_mem_read(g_primary_rt, addr, buf, max_len, out_len);
}
static int primary_mem_write(void* user, uint32_t addr, const uint8_t* buf,
                             size_t len) {
    (void)user;
    if (!g_primary_rt) return -1;
    return nb_runtime_mem_write(g_primary_rt, addr, buf, len);
}

/* Bridge a string from caller (g_primary_rt) memory into the target
 * module's bridge region. Used by host_call's string arguments and the
 * cortex's plans. The shell is the only place that
 * knows the per-module bridge_base/bridge_top/bridge_hwm state.
 *
 * Return codes:
 *    0 — bridged into target's NB memory; *out_addr is the new address
 *    1 — target is a host-side driver (no NB app); caller should pass
 *        the original caller-memory address through unchanged because
 *        host drivers read via g_primary_rt = caller's memory anyway
 *   -1 — error (target not found at all, or bridge full) */
#ifdef NEOS_MEM_TRACE
#include "shell_memtrace.h"
#endif

static shell_t* g_bridge_shell = NULL;
static int shell_host_bridge_str(const char* target_module,
                                 const uint8_t* bytes, uint32_t len,
                                 uint32_t* out_addr) {
    if (!g_bridge_shell || !target_module || !bytes || !out_addr) return -1;
    app_t* callee = find_app_by_name(g_bridge_shell, target_module);
    if (!callee) {
        /* Not an NB app — likely a host-side driver. Caller should
         * pass the address through; the host driver reads from
         * g_primary_rt = caller's memory. */
        return 1;
    }
    if (callee->parked) app_wake(g_bridge_shell, callee);
    if (callee->bridge_top == 0) return -1;
    if (callee->bridge_hwm + len > callee->bridge_top) {
        callee->bridge_hwm = callee->bridge_base;  /* wrap */
    }
    uint32_t dest = callee->bridge_hwm;
    if (nb_runtime_mem_write(callee->rt, dest, bytes, len) != 0) return -1;
    callee->bridge_hwm += len;
    *out_addr = dest;
    return 0;
}

/* After the desktop posted a call into a module: draw what the module
 * drew in its last finished posted call (kernel lock held, core 0). */
static void after_post(const char* module) {
    host_draw_replay("host_draw", module);
}

shell_t* shell_create(const shell_config* user_cfg) {
    shell_t* sh = calloc(1, sizeof(shell_t));
    if (!sh) return NULL;
    if (user_cfg) sh->cfg = *user_cfg;
    /* Defaults */
    if (sh->cfg.canvas_width  <= 0) sh->cfg.canvas_width  = 320;
    if (sh->cfg.canvas_height <= 0) sh->cfg.canvas_height = 240;
    if (sh->cfg.frame_interval_us < 0) sh->cfg.frame_interval_us = 0;
    /* Without explicit flags, enable everything by default. A struct
     * zero-init would turn everything off, so treat that as "enable
     * all" unless the user sets any flag non-zero. */
    int any_set = sh->cfg.enable_draw | sh->cfg.enable_audio
                | sh->cfg.enable_input | sh->cfg.enable_persist
                | sh->cfg.enable_clipboard;
    if (!any_set) {
        sh->cfg.enable_draw = 1;
        sh->cfg.enable_audio = 1;
        sh->cfg.enable_input = 1;
        sh->cfg.enable_persist = 1;
        sh->cfg.enable_clipboard = 1;
    }

    sh->k = kernel_create();
    /* before any module registers: the system's domain number from a
     * hardware random number (kernel.h "Domains") */
    if (sh->k) kernel_domain_seed(sh->k, arch_random32());
    if (!sh->k) { free(sh); return NULL; }
    g_clamp_shell = sh;

    /* Make this shell available to the bridge_str helper used by
     * host_call's string arguments. Single-shell setup; if multi-shell ever
     * comes up we need a lookup. */
    g_bridge_shell = sh;
    g_room_shell = sh;
    nb_set_mem_room(mem_room);

    /* Register drivers */
    host_log_config lcfg = {0};
    switch (sh->cfg.log_sink) {
        case 1: lcfg.sink = HOST_LOG_STDOUT; break;
        case 2: lcfg.sink = HOST_LOG_NULL;   break;
        default: lcfg.sink = HOST_LOG_STDERR; break;
    }
    lcfg.mem_read = primary_mem_read;    /* host_print_str prints the text */
    if (host_log_register(sh->k, "host_log", &lcfg) != K_OK) goto fail;

    /* host_mem — bump allocator for translate/ml/network modules. */
    if (host_mem_register(sh->k, "host_mem") != K_OK) goto fail;

    /* host_time — kernel-owned time source (ARM Generic Timer). Any module
     * that wants to know the current time calls host_time_ms(). Modules
     * never read the hardware directly, never count frames themselves. */
    if (host_time_register(sh->k, "host_time") != K_OK) goto fail;

    /* host_dispatch — host_call / host_post by the function's name only:
     * any module can hand the kernel a function's name and i32 args, and
     * the kernel finds the module that provides it and calls it. The
     * terminal, the repl and the IDE use it for what the user types. */
    {
        host_dispatch_config dcfg = {
            .mem_read = primary_mem_read,
            .mem_user = NULL,
            .bridge_str = shell_host_bridge_str,
            .after_post = after_post,
        };
        if (host_dispatch_register(sh->k, "host_dispatch", &dcfg) != K_OK) goto fail;
    }

    /* host_kreg — kernel-registry introspection. Lets NB modules walk the
     * kernel's module/function registry. The terminal uses these to
     * implement `modules` and `exports <mod>` commands. */
    {
        host_kreg_config kcfg = {
            .mem_read  = primary_mem_read,
            .mem_write = primary_mem_write,
            .mem_user  = NULL,
        };
        if (host_kreg_register(sh->k, "host_kreg", &kcfg) != K_OK) goto fail;
    }

    /* host_genesis — load NB modules from the genesis pool by name.
     * The terminal's `load <name>` command drives this. */
    {
        host_genesis_config gcfg = {
            .sh        = sh,
            .mem_read  = primary_mem_read,
            .mem_user  = NULL,
        };
        if (host_genesis_register(sh->k, "host_genesis", &gcfg) != K_OK) goto fail;
    }

    /* host_stubs — placeholder I/O primitives so the 8 genesis I/O
     * modules (fetch/gfx/gpu/net/serial/sound/win/worker) can load.
     * Real implementations belong in dedicated drivers. */
    if (host_stubs_register(sh->k) != K_OK) goto fail;

    /* host_cortex — runs plans (call sequences written by the cortex
     * module) through the kernel, hashes names, keeps weights in the
     * cortex module's file. */
    {
        g_data_shell = sh;
        host_plan_config pcfg = {
            .mem_read   = primary_mem_read,
            .bridge_str = shell_host_bridge_str,
            .data_get   = shell_data_get,
            .data_put   = shell_data_put,
            .caller     = shell_caller_name,
        };
        if (host_plan_register(sh->k, "host_cortex", &pcfg) != K_OK) goto fail;
    }

    if (sh->cfg.enable_draw) {
        host_draw_config dcfg = {
            .backend = HOST_DRAW_BACKEND_FRAMEBUFFER,
            .width = sh->cfg.canvas_width, .height = sh->cfg.canvas_height,
            .mem_read = primary_mem_read,
        };
        if (host_draw_register(sh->k, "host_draw", &dcfg) != K_OK) goto fail;
        /* One canvas: drawing runs on core 0, whichever core calls. */
        kernel_pin(sh->k, "host_draw", 0);
        kernel_set_post_cb(sh->k, host_draw_post_event);
    }
    if (sh->cfg.enable_audio) {
        host_audio_config acfg = { .backend = HOST_AUDIO_BACKEND_BUFFER };
        if (host_audio_register(sh->k, "host_audio", &acfg) != K_OK) goto fail;
    }
    if (sh->cfg.enable_input) {
        host_input_config icfg = {
            .backend = HOST_INPUT_BACKEND_SCRIPTED,
            .kernel = sh->k,
        };
        if (host_input_register("host_input", &icfg) != K_OK) goto fail;
    }
    if (sh->cfg.enable_persist) {
        host_persist_config pcfg = {
            .backend = sh->cfg.persist_block_read
                ? HOST_PERSIST_BACKEND_BLOCK
                : (sh->cfg.persist_path
                    ? HOST_PERSIST_BACKEND_FILE
                    : HOST_PERSIST_BACKEND_MEMORY),
            .path = sh->cfg.persist_path,
            .block_read  = sh->cfg.persist_block_read,
            .block_write = sh->cfg.persist_block_write,
            .block_ctx   = sh->cfg.persist_block_ctx,
            .block_start_lba = sh->cfg.persist_block_start_lba,
            .block_lba_count = sh->cfg.persist_block_lba_count,
            .mem_read = primary_mem_read,
            .mem_write = primary_mem_write,
        };
        if (host_persist_register(sh->k, "host_persist", &pcfg) != K_OK) goto fail;
    }
    if (sh->cfg.enable_clipboard) {
        host_clipboard_config ccfg = {
            .backend = sh->cfg.clipboard_path
                ? HOST_CLIPBOARD_BACKEND_FILE
                : HOST_CLIPBOARD_BACKEND_MEMORY,
            .path = sh->cfg.clipboard_path,
            .mem_read = primary_mem_read,
            .mem_write = primary_mem_write,
        };
        if (host_clipboard_register(sh->k, "host_clip", &ccfg) != K_OK) goto fail;
    }

    /* host_sys — key events (from the platform console) and module
     * loading from source text. */
    {
        host_sys_config scfg = { .getc = sh->cfg.console_getc,
                                 .now_ms = host_time_now_ms };
#ifdef NEOS_MEM_TRACE
        g_mt_getc = sh->cfg.console_getc;
        scfg.getc = mt_getc;
#endif
        if (host_sys_register(sh->k, "host_sys", &scfg) != K_OK) goto fail;
        wasm_type p2[2] = { WT_I32, WT_I32 };
        if (kernel_register_function(sh->k, "host_sys", "host_load_source",
                                     p2, 2, WT_I32, hs_load_source, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_run_source",
                                     p2, 2, WT_I32, hs_run_source, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_replace_source",
                                     p2, 2, WT_I32, hs_replace_source, 0, sh) != K_OK)
            goto fail;
        wasm_type p3[3] = { WT_I32, WT_I32, WT_I32 };
        if (kernel_register_function(sh->k, "host_sys", "host_cas10_get",
                                     p3, 3, WT_I32, hs_cas10_get, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_cas10_set",
                                     p3, 3, WT_VOID, hs_cas10_set, 0, sh) != K_OK)
            goto fail;
        wasm_type p4[4] = { WT_I32, WT_I32, WT_I32, WT_I32 };
        wasm_type p5[5] = { WT_I32, WT_I32, WT_I32, WT_I32, WT_I32 };
        if (kernel_register_function(sh->k, "host_sys", "host_cas9_get",
                                     p4, 4, WT_I32, hs_cas9_get, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_cas10_count",
                                     p4, 1, WT_I32, hs_cas10_count, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_cas10_key",
                                     p4, 4, WT_I32, hs_cas10_key, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_cas10_val",
                                     p4, 4, WT_I32, hs_cas10_val, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_cas10_has",
                                     p4, 2, WT_I32, hs_cas10_has, 0, sh) != K_OK)
            goto fail;
        if (kernel_register_function(sh->k, "host_sys", "host_cas10_str",
                                     p4, 4, WT_I32, hs_cas10_str, 0, sh) != K_OK)
            goto fail;
        if (kernel_register_function(sh->k, "host_sys", "host_cas10_default",
                                     p4, 3, WT_VOID, hs_cas10_default, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_cas10_put",
                                     p4, 3, WT_VOID, hs_cas10_put, 0, sh) != K_OK)
            goto fail;
        if (kernel_register_function(sh->k, "host_sys", "host_card_list",
                                     p4, 4, WT_I32, hs_card_list, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_card_read",
                                     p5, 5, WT_I32, hs_card_read, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_card_append",
                                     p4, 4, WT_I32, hs_card_append, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_card_delete",
                                     p4, 2, WT_I32, hs_card_delete, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_card_rescan",
                                     p4, 0, WT_I32, hs_card_rescan, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_card_volume",
                                     p4, 3, WT_I32, hs_card_volume, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_card_status",
                                     p4, 2, WT_I32, hs_card_status, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_load_failed",
                                     p4, 3, WT_I32, hs_load_failed, 0, sh) != K_OK)
            goto fail;
        if (kernel_register_function(sh->k, "host_sys", "host_mod_lines",
                                     p4, 1, WT_I32, hs_mod_lines, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_mod_line",
                                     p4, 4, WT_I32, hs_mod_line, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_mod_text",
                                     p4, 4, WT_I32, hs_mod_text, 0, sh) != K_OK)
            goto fail;
        if (kernel_register_function(sh->k, "host_sys", "host_cas10_num",
                                     p4, 4, WT_I32, hs_cas10_num, 0, sh) != K_OK)
            goto fail;
        if (kernel_register_function(sh->k, "host_sys", "host_data_read",
                                     p4, 4, WT_I32, hs_data_read, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_data_write",
                                     p4, 4, WT_I32, hs_data_write, 0, sh) != K_OK)
            goto fail;
        if (kernel_register_function(sh->k, "host_sys", "host_mem_copy",
                                     p4, 3, WT_I32, hs_mem_copy, 0, sh) != K_OK)
            goto fail;
        if (kernel_register_function(sh->k, "host_sys", "host_dirty_seq",
                                     NULL, 0, WT_I32, hs_dirty_seq, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_on_change",
                                     p4, 2, WT_I32, hs_on_change, 0, sh) != K_OK)
            goto fail;
        if (kernel_register_function(sh->k, "host_sys", "host_power",
                                     p4, 1, WT_I32, hs_power, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_mod_unload",
                                     p4, 1, WT_I32, hs_mod_unload, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_usb_device",
                                     p4, 3, WT_I32, hs_usb_device, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_card_stat",
                                     p4, 1, WT_I32, hs_card_stat, 0, sh) != K_OK ||
            neos_net_register(sh->k, sh) != 0 ||
            kernel_register_function(sh->k, "host_sys", "host_serial_raw",
                                     p4, 1, WT_I32, hs_serial_raw, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_serial_write",
                                     p4, 2, WT_I32, hs_serial_write, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_serial_read",
                                     p4, 2, WT_I32, hs_serial_read, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_mmio_read",
                                     p4, 1, WT_I32, hs_mmio_read, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_mmio_write",
                                     p4, 2, WT_VOID, hs_mmio_write, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_fw_prop",
                                     p4, 3, WT_I32, hs_fw_prop, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_card_test",
                                     p4, 2, WT_I32, hs_card_test, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_mod_delete",
                                     p4, 1, WT_I32, hs_mod_delete, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_mod_domain",
                                     p4, 2, WT_I32, hs_mod_domain, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_mod_trust",
                                     p4, 1, WT_I32, hs_mod_trust, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_domain_new",
                                     NULL, 0, WT_I32, hs_domain_new, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_mod_domain_of",
                                     p4, 1, WT_I32, hs_mod_domain_of, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_fn_share",
                                     p4, 2, WT_I32, hs_fn_share, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_data_size",
                                     p4, 2, WT_I32, hs_data_size, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_data_read_at",
                                     p5, 5, WT_I32, hs_data_read_at, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_hw_watchdog",
                                     p4, 1, WT_I32, hs_hw_watchdog, 0, sh) != K_OK ||
            kernel_register_function(sh->k, "host_sys", "host_load_last",
                                     p4, 3, WT_I32, hs_load_last, 0, sh) != K_OK)
            goto fail;
    }

    if (build_host_bindings(sh) != 0) goto fail;
    kernel_set_wasm_invoker(sh->k, shell_wasm_invoker, sh);

    return sh;

fail:
    shell_destroy(sh);
    return NULL;
}

kernel_t* shell_kernel(shell_t* sh) { return sh ? sh->k : NULL; }

int shell_call(shell_t* sh, const char* mod, const char* fn,
               const wasm_val* args, int n_args, wasm_val* out) {
    if (!sh) return -1;
#ifdef NEOS_MEM_TRACE
    if (fn && !strcmp(fn, "desktop_pump")) mt_pump(sh);
#endif
    /* Set primary_rt so host_mem and other memory-bridged primitives can
     * find the calling app's linear memory. */
    nb_runtime* prev = g_primary_rt;
    for (int i = 0; i < sh->n_apps; i++) {
        if ((*sh->apps[i]).name && !strcmp((*sh->apps[i]).name, mod)) {
            g_primary_rt = (*sh->apps[i]).rt;
            break;
        }
    }
    int rc = kernel_call(sh->k, mod, fn, args, n_args, out);
    g_primary_rt = prev;
#ifdef NEOS_MEM_TRACE
    /* while the tour goes on, the session comes back each step */
    if (fn && !strcmp(fn, "desktop_pump") && !mt_done() && rc == K_OK && out &&
        out->v.i32 > MT_STEP_MS / 4)
        out->v.i32 = MT_STEP_MS / 4;
#endif
    return rc;
}

int shell_tick(shell_t* sh) {
    if (!sh) return -1;
    /* Poll input */
    if (sh->cfg.enable_input) {
        host_input_poll("host_input");
    }
    /* Call tick() on every app that has one */
    int ticked = 0;
    for (int i = 0; i < sh->n_apps; i++) {
        if (!(*sh->apps[i]).has_tick) continue;
        /* Set the primary rt for memory-bridge routing before each
         * app's tick. Simple multi-app strategy; swap as tick rotates. */
        g_primary_rt = (*sh->apps[i]).rt;
        kernel_call(sh->k, (*sh->apps[i]).name, "tick", NULL, 0, NULL);
        ticked++;
    }
    return ticked;
}

int shell_run(shell_t* sh, int frames) {
    if (!sh) return -1;
    int run = 0;
    while (frames < 0 || run < frames) {
        shell_tick(sh);
        run++;
        if (sh->cfg.frame_interval_us > 0) {
            usleep((useconds_t)sh->cfg.frame_interval_us);
        }
    }
    return run;
}

const uint8_t* shell_framebuffer(shell_t* sh) {
    if (!sh || !sh->cfg.enable_draw) return NULL;
    return host_draw_pixels("host_draw");
}
int shell_framebuffer_width(shell_t* sh) {
    return sh ? sh->cfg.canvas_width : 0;
}
int shell_framebuffer_height(shell_t* sh) {
    return sh ? sh->cfg.canvas_height : 0;
}

int shell_save_screenshot(shell_t* sh, const char* path) {
    if (!sh || !sh->cfg.enable_draw) return -1;
    return host_draw_save_ppm("host_draw", path);
}

int shell_call_text(shell_t* sh, const char* fn, char* buf, int max) {
    if (!sh || !fn || !buf || max <= 1) return -1;
    char mod[64];
    if (kernel_provider(sh->k, fn, mod, sizeof mod) != 1) return -1;
    bridge_job* job = calloc(1, sizeof *job);
    if (!job) return -1;
    if (max - 1 > BRIDGE_MAX) max = BRIDGE_MAX + 1;
    job->sh = sh;
    job->callee = mod;
    job->c.n = 1;
    job->c.arg[0] = 0;
    job->c.out[0] = 1;
    job->c.len[0] = (uint32_t)(max - 1);
    wasm_val args[2] = { { .t = WT_I32, .v.i32 = 0 },
                         { .t = WT_I32, .v.i32 = max - 1 } };
    wasm_val ret = { .t = WT_I32, .v.i32 = -1 };
    int rc = kernel_call_prep(sh->k, mod, fn, args, 2, &ret, bridge_prep, job);
    int n = -1;
    if (rc == K_OK && job->c.dest[0] && ret.v.i32 >= 0) {
        n = ret.v.i32 < max - 1 ? ret.v.i32 : max - 1;
        memcpy(buf, job->c.buf[0], (size_t)n);
        buf[n] = 0;
    }
    free(job);
    return n;
}

int shell_inject_key(shell_t* sh, int code, int down) {
    if (!sh || !sh->cfg.enable_input) return -1;
    return host_input_inject_key("host_input", code, down);
}
int shell_inject_mouse(shell_t* sh, int x, int y) {
    if (!sh || !sh->cfg.enable_input) return -1;
    return host_input_inject_mouse("host_input", x, y);
}
int shell_inject_click(shell_t* sh, int x, int y) {
    if (!sh || !sh->cfg.enable_input) return -1;
    return host_input_inject_click("host_input", x, y);
}

void shell_destroy(shell_t* sh) {
    if (!sh) return;
    /* Free apps first — they reference the runtime */
    for (int i = 0; i < sh->n_apps; i++) {
        app_t* a = (sh->apps[i]);
        if (a->rt) nb_runtime_free(a->rt);
        if (a->bc) nb_bytecode_free(a->bc);
        if (a->mod) nb_free(a->mod);
        for (int j = 0; j < a->n_fn_names; j++) free(a->fn_names[j]);
        free(a->fn_names);
        for (int j = 0; j < a->n_extern_ctxs; j++) {
            extern_ctx* ec = (extern_ctx*)a->extern_ctxs[j];
            if (ec) {
                free((void*)ec->mod);
                free((void*)ec->fn);
                free(ec);
            }
        }
        free(a->extern_ctxs);
        free(a->name);
    }
    for (int i = 0; i < sh->n_pools; i++) free(sh->pools[i]);
    free(sh->pools);
    free(sh->apps);

    /* Shutdown drivers (kernel still needed for unregister path) */
    if (sh->k) {
        if (sh->cfg.enable_clipboard) host_clipboard_shutdown(sh->k, "host_clip");
        if (sh->cfg.enable_persist)   host_persist_shutdown  (sh->k, "host_persist");
        if (sh->cfg.enable_input)     host_input_shutdown    ("host_input");
        if (sh->cfg.enable_audio)     host_audio_shutdown    (sh->k, "host_audio");
        if (sh->cfg.enable_draw)      host_draw_shutdown     (sh->k, "host_draw");
        host_log_shutdown(sh->k, "host_log");
        kernel_destroy(sh->k);
    }
    free_host_bindings(sh);
    g_primary_rt = NULL;
    free(sh);
}
