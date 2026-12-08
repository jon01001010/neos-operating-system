/* shell_memtrace.h: what each module's memory really holds (a measuring
 * build only: make EXTRA_CFLAGS=-DNEOS_MEM_TRACE; the watch port takes
 * the same flag). Included once, by shell_host.c, inside its
 * #ifdef NEOS_MEM_TRACE; nothing here is built otherwise.
 *
 * Memory is handed out zeroed (calloc, the tail of a grow memset), so a
 * 4 KB piece with a byte that is not 0 was written. The scan is a lower
 * bound (a 0 written over a 0 is not seen) and needs nothing from the
 * interpreter or the native code: it reads the memory itself. Each
 * module's memory is scanned when it is parked or unloaded (its memory
 * is freed then) and at each report; the touched pieces of every life
 * of it are kept together (a map per module).
 *
 * The layout a module's declared pages D give it (nb_parse.c,
 * shell_load_nb_source): its own data from 0, the string constants at
 * D*64K - 24K (8 KB), the bridge (strings and buffers other modules
 * pass) in the top 16 KB; pages grown later lie above D*64K.
 *
 * THE TOUR: from the first desktop_pump on, after MT_START_MS, each
 * module that may have a window (not a service, library, data, font,
 * math, translator, firmware or input) is opened with desktop_open,
 * given the keys Down Down Up x (as typed: host_key_poll), and closed
 * with desktop_close, one step every MT_STEP_MS, between two pumps (never
 * inside one). While it goes on the session is asked back each step
 * (shell_call caps desktop_pump's wait) and the screen is held on
 * (power_hold, where a module has it: the watch turns it off after 30 s,
 * and then nothing is pumped). Then the report, on the log:
 *   [mt] begin STAGE
 *   [mt] NAME CAT D NOW MAX OWN_HI OWN_PC STR_PC BR_PC GROWN_PC SRC BLK FN PARKED WAKES HELD HMOST
 *   [mt] end STAGE
 * D declared pages, NOW the pages it has now (0 parked), MAX the most it
 * had; OWN_HI one past the highest written byte of its own data (below
 * the string area, or in grown pages); OWN_PC, STR_PC, BR_PC, GROWN_PC
 * written 4 KB pieces in its own data, the string area, the bridge and
 * the pages above D; SRC the bytes of its text held now, BLK of its data
 * blocks held, FN of its function names; PARKED 1 if parked now; WAKES how
 * often it was built again; HELD the bytes of memory it holds now (4 KB
 * granules, grown as touched: nb_interp.c), HMOST the most it held. STAGE is "boot" (when the tour starts) and
 * "tour" (after it). The entry size (app_t) is said once. */

#ifndef MT_START_MS
#define MT_START_MS 20000
#endif
#ifndef MT_STEP_MS
#define MT_STEP_MS 1500
#endif
#define MT_MAX     320
#define MT_PIECES  4096          /* 256 pages of 4 KB pieces in a map */

typedef struct {
    char     name[40];
    char     cat[16];
    int      decl, maxp, wakes, parks;
    uint32_t own_hi;
    uint32_t held_most;          /* the most bytes it held (4 KB granules) */
    uint8_t  map[MT_PIECES / 8];
} mt_rec;
static mt_rec* g_mt;
static int     g_mt_n;

static mt_rec* mt_find(app_t* a) {
    if (!a || !a->name) return NULL;
    if (!g_mt) { g_mt = calloc(MT_MAX, sizeof *g_mt); if (!g_mt) return NULL; }
    for (int i = 0; i < g_mt_n; i++) if (!strcmp(g_mt[i].name, a->name)) return &g_mt[i];
    if (g_mt_n >= MT_MAX) return NULL;
    mt_rec* r = &g_mt[g_mt_n++];
    snprintf(r->name, sizeof r->name, "%s", a->name);
    char v[24];
    if (a->src && header_value(a->src, "memory", v, sizeof v)) r->decl = atoi(v);
    if (r->decl <= 0) r->decl = 1;
    if (a->src && header_value(a->src, "category", v, sizeof v))
        snprintf(r->cat, sizeof r->cat, "%s", v);
    else snprintf(r->cat, sizeof r->cat, "-");
    for (char* c = r->cat; *c; c++) if (*c == ' ') *c = 0;
    return r;
}

static void mt_scan(app_t* a) {
    mt_rec* r = mt_find(a);
    if (!r || !a->rt || a->parked) return;
    size_t size = nb_runtime_mem_size(a->rt);
    if (!size) return;
    size_t hm = nb_runtime_mem_held_most(a->rt);
    if (hm > r->held_most) r->held_most = (uint32_t)hm;
    int pages = (int)(size / 65536u);
    if (pages > r->maxp) r->maxp = pages;
    uint32_t top = (uint32_t)r->decl * 65536u;
    uint32_t str_at = top >= 24576 ? top - 24576 : 0;
    static uint8_t buf[4096];
    for (uint32_t off = 0; off < size; off += 4096) {
        size_t got = 0;
        if (nb_runtime_mem_read(a->rt, off, buf, sizeof buf, &got) != 0 || got == 0) break;
        int hi = -1;
        for (int i = (int)got - 1; i >= 0; i--) if (buf[i]) { hi = i; break; }
        if (hi < 0) continue;
        uint32_t pc = off / 4096;
        if (pc < MT_PIECES) r->map[pc / 8] |= (uint8_t)(1u << (pc % 8));
        int own = off < str_at || off >= top;
        if (own && off + (uint32_t)hi + 1 > r->own_hi) r->own_hi = off + (uint32_t)hi + 1;
    }
}

static void mt_note_park(app_t* a) { mt_scan(a); mt_rec* r = mt_find(a); if (r) r->parks++; }
static void mt_note_wake(app_t* a) { mt_rec* r = mt_find(a); if (r) r->wakes++; }

static void mt_report(shell_t* sh, const char* stage) {
    for (int i = 0; i < sh->n_apps; i++) if (sh->apps[i]->name) mt_scan(sh->apps[i]);
    fprintf(stderr, "[mt] begin %s (entry %u bytes, %d modules)\n", stage,
            (unsigned)sizeof(app_t), sh->n_apps);
    for (int i = 0; i < sh->n_apps; i++) {
        app_t* a = sh->apps[i];
        mt_rec* r = mt_find(a);
        if (!r) continue;
        uint32_t top = (uint32_t)r->decl * 65536u;
        uint32_t str_at = top >= 24576 ? top - 24576 : 0, br_at = top >= 16384 ? top - 16384 : 0;
        int own = 0, str = 0, br = 0, grown = 0;
        for (uint32_t pc = 0; pc < MT_PIECES; pc++) {
            if (!(r->map[pc / 8] & (1u << (pc % 8)))) continue;
            uint32_t off = pc * 4096u;
            if (off >= top) grown++;
            else if (off >= br_at) br++;
            else if (off >= str_at) str++;
            else own++;
        }
        size_t srcb = a->src ? strlen(a->src) + 1 : 0, blkb = 0, fnb = 0;
        for (int b = 0; b < a->n_blk; b++) if (a->blk[b].text) blkb += (size_t)a->blk[b].len + 1;
        for (int f = 0; f < a->n_fn_names; f++) if (a->fn_names[f]) fnb += strlen(a->fn_names[f]) + 1 + sizeof(char*);
        int now = a->rt && !a->parked ? (int)(nb_runtime_mem_size(a->rt) / 65536u) : 0;
        size_t held = a->rt && !a->parked ? nb_runtime_mem_held(a->rt) : 0;
        fprintf(stderr, "[mt] %s %s %d %d %d %u %d %d %d %d %u %u %u %d %d %u %u\n",
                r->name, r->cat, r->decl, now, r->maxp, (unsigned)r->own_hi,
                own + grown, str, br, grown, (unsigned)srcb, (unsigned)blkb, (unsigned)fnb,
                a->parked, r->wakes, (unsigned)held, (unsigned)r->held_most);
    }
    fprintf(stderr, "[mt] end %s\n", stage);
}

/* ── the tour ── */
static int (*g_mt_getc)(void);
static int g_mt_keys[8], g_mt_nkeys;
static int mt_getc(void) {
    if (g_mt_nkeys > 0) {
        int c = g_mt_keys[0];
        g_mt_nkeys--;
        memmove(g_mt_keys, g_mt_keys + 1, (size_t)g_mt_nkeys * sizeof(int));
        return c;
    }
    return g_mt_getc ? g_mt_getc() : -1;
}

static int mt_tourable(app_t* a) {
    static const char* skip[] = { "service", "library", "data", "font", "math", "translate",
                                  "firmware", "input", NULL };
    mt_rec* r = mt_find(a);
    if (!r) return 0;
    for (int i = 0; skip[i]; i++) if (!strcmp(r->cat, skip[i])) return 0;
    return 1;
}

static int mt_call_name(shell_t* sh, const char* fn, const char* name) {
    char mod[64];
    if (kernel_provider(sh->k, fn, mod, sizeof mod) != 1) return -1;
    uint32_t addr = 0;
    if (shell_host_bridge_str(mod, (const uint8_t*)name, (uint32_t)strlen(name) + 1, &addr) != 0)
        return -1;
    wasm_val arg = { 0 }, out = { 0 };
    arg.t = WT_I32; arg.v.i32 = (int32_t)addr;
    nb_runtime* prev = g_primary_rt;
    app_t* m = find_app_by_name(sh, mod);
    if (m) g_primary_rt = m->rt;
    int rc = kernel_call(sh->k, mod, fn, &arg, 1, &out);
    g_primary_rt = prev;
    return rc == K_OK ? out.v.i32 : -1;
}

static int g_mt_done;
static int mt_done(void) { return g_mt_done; }
static void mt_pump(shell_t* sh) {
    static int32_t first = -1, last;
    static int idx = -1, step;
    int done = g_mt_done;
    if (done) return;
    int32_t now = host_time_now_ms();
    /* the screen stays on while the tour goes (the watch: power.nb would
     * turn it off after 30 s, and then nothing is pumped) */
    static int32_t held = -100000;
    if (now - held > 5000) {
        held = now;
        char pm[64];
        if (kernel_provider(sh->k, "power_hold", pm, sizeof pm) == 1) {
            wasm_val a = { 0 }, o = { 0 };
            a.t = WT_I32; a.v.i32 = 60;
            kernel_call(sh->k, pm, "power_hold", &a, 1, &o);
        }
    }
    if (first < 0) { first = now; last = now; return; }
    if (now - first < MT_START_MS || now - last < MT_STEP_MS) return;
    last = now;
    if (idx < 0) { mt_report(sh, "boot"); idx = 0; step = 0; }
    while (idx < sh->n_apps && (!sh->apps[idx]->name || !mt_tourable(sh->apps[idx]))) idx++;
    if (idx >= sh->n_apps) { mt_report(sh, "tour"); g_mt_done = 1; return; }
    app_t* a = sh->apps[idx];
    char name[64];
    snprintf(name, sizeof name, "%s", a->name);
    if (step == 0) {
        int r = mt_call_name(sh, "desktop_open", name);
        fprintf(stderr, "[mt] open %s -> %d\n", name, r);
        step = 1;
    } else if (step == 1) {
        g_mt_keys[0] = 2; g_mt_keys[1] = 2; g_mt_keys[2] = 1; g_mt_keys[3] = 'x';
        g_mt_nkeys = 4;
        step = 2;
    } else {
        int r = mt_call_name(sh, "desktop_close", name);
        fprintf(stderr, "[mt] close %s -> %d\n", name, r);
        step = 0;
        idx++;
    }
}
