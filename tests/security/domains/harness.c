/* harness.c: hostile-module harness for NEos domains.
 *
 * Builds the real shell (shell/shell_host.c is #included, nothing in it
 * is changed) with the real kernel, host services, NB runtime and FAT
 * code, for aarch64 Linux, run under qemu-aarch64. It mounts a card
 * image (MODULES + FOREIGN, as on the Pi), boots it the way
 * init/kernel_main.c does (shell_use_card, shell_init_modules), and then
 * runs scenarios against the hostile modules.
 *
 *   harness CARD.img dump            list every function the kernel has
 *                                    (module domain n_params ret), for
 *                                    gen_callall.py
 *   harness CARD.img calls           call every export t_* of every
 *                                    FOREIGN module (from C, as the desktop
 *                                    or the shell does: the module runs in
 *                                    its own domain) and report rc
 *   harness CARD.img squat           name squatting / stale extern cache
 *   harness CARD.img spin            CPU: one call of a FOREIGN tick
 *   harness CARD.img fntable         kernel function table exhaustion
 *   harness CARD.img star            a FOREIGN module named "*" and the guard
 *   harness CARD.img forge FILE      load FILE as the forge does
 *                                    (host_load_source flags) and call its t_*
 *
 * Pi-only symbols are stubbed below. */
#define main shell_unused_main
#include "../../../shell/shell_host.c"
#undef main
#include <signal.h>
#include <sys/time.h>

/* ── stubs for what only the Pi has ─────────────────────────────────── */
int mbox_call(volatile uint32_t* buf) { (void)buf; return -1; }
int pi_usb_describe(int index, char* out, int max) { (void)index; if (max) out[0] = 0; return -1; }
void pi_sdhost_clock_info(uint32_t* a, int* b, uint32_t* c) { if (a) *a = 0; if (b) *b = 0; if (c) *c = 0; }
int pi_block_init_sdhost(pi_block_dev* out) { (void)out; return -1; }
int pi_block_init_emmc(pi_block_dev* out) { (void)out; return -1; }
void arch_watchdog(int s) { (void)s; }
void arch_restart(void) { printf("[stub] arch_restart called\n"); }
void arch_halt(void) { printf("[stub] arch_halt called\n"); }

static FILE* img;
static int rd(void* c, uint64_t lba, uint32_t n, void* b) {
    (void)c; fseek(img, (long)(lba * 512), SEEK_SET);
    return fread(b, 512, n, img) == n ? 0 : -1;
}
static int wr(void* c, uint64_t lba, uint32_t n, const void* b) {
    (void)c; fseek(img, (long)(lba * 512), SEEK_SET);
    return fwrite(b, 512, n, img) == n ? 0 : -1;
}

static double now_s(void) {
    struct timeval tv; gettimeofday(&tv, NULL);
    return tv.tv_sec + tv.tv_usec / 1e6;
}

static shell_t* SH;
static kernel_t* K;

static const char* dom_name(uint32_t d) {
    static char b[32];
    if (d == kernel_system_domain(K)) return "SYSTEM";
    if (d == 0) return "nobody";
    if (d == K_DOMAIN_NONE) return "(none)";
    snprintf(b, sizeof b, "%08x", (unsigned)d);
    return b;
}

/* Counters of what a hostile module should never cause. */
static uint32_t g_trusted_before;
static int count_system(void) {
    int n = 0;
    for (int i = 0; i < SH->n_apps; i++)
        if ((*SH->apps[i]).name && kernel_domain(K, (*SH->apps[i]).name) == kernel_system_domain(K)) n++;
    return n;
}

static void boot(const char* card_path) {
    img = fopen(card_path, "r+b");
    if (!img) { printf("cannot open %s\n", card_path); exit(2); }
    static pi_block_dev dev;
    dev.read = rd; dev.write = wr;
    static fat_fs card;
    if (fat_mount(&card, &dev) != 0) { printf("mount failed\n"); exit(2); }
    shell_config cfg = {0};
    cfg.canvas_width = 800; cfg.canvas_height = 480;
    cfg.enable_draw = 1; cfg.enable_audio = 1; cfg.enable_input = 1;
    cfg.enable_persist = 1; cfg.enable_clipboard = 1;
    cfg.log_sink = 1;
    SH = shell_create(&cfg);
    if (!SH) { printf("shell_create failed\n"); exit(2); }
    K = shell_kernel(SH);
    kernel_lock();
    int loaded = shell_use_card(SH, &card);
    printf("[harness] %d modules loaded from the card\n", loaded);
    char session[64] = "";
    if (kernel_provider(K, "desktop_pump", session, sizeof session) == 1) kernel_pin(K, session, 0);
    shell_init_modules(SH);
    printf("[harness] booted: %d system modules\n", count_system());
}

static void pump(int n) {
    char session[64] = "";
    for (int i = 0; i < n; i++) {
        wasm_val r = {0};
        if (kernel_provider(K, "desktop_pump", session, sizeof session) == 1)
            shell_call(SH, session, "desktop_pump", NULL, 0, &r);
        shell_change_run(SH);
    }
}

/* ── dump ───────────────────────────────────────────────────────────── */
static void do_dump(void) {
    static module_info mods[1024];
    static fn_info fns[8192];
    int nm = 1024;
    kernel_list_modules(K, mods, &nm);
    for (int m = 0; m < nm; m++) {
        int nf = 8192;
        if (kernel_list_functions(K, mods[m].name, fns, &nf) != K_OK) continue;
        for (int f = 0; f < nf; f++)
            printf("FN %s %s %d %d %s\n", mods[m].name, fns[f].name, fns[f].n_params,
                   fns[f].ret != WT_VOID, dom_name(kernel_domain(K, mods[m].name)));
    }
}

/* ── snapshot of state a hostile module must not change ─────────────── */
typedef struct { char name[64]; uint32_t dom; char dir[12]; uint32_t fsum; int nblk; } snap_t;
static snap_t snap[1024];
static int n_snap;
static uint32_t app_sum(app_t* a) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < a->n_c10; i++) {
        for (const char* p = a->c10[i].key; *p; p++) { h ^= (uint8_t)*p; h *= 16777619u; }
        for (const char* p = a->c10[i].val; *p; p++) { h ^= (uint8_t)*p; h *= 16777619u; }
    }
    for (int b = 0; b < a->n_blk; b++)
        for (int j = 0; a->blk[b].text && j < a->blk[b].len; j++) { h ^= (uint8_t)a->blk[b].text[j]; h *= 16777619u; }
    return h;
}
static void take_snap(void) {
    n_snap = 0;
    for (int i = 0; i < SH->n_apps && n_snap < 1024; i++) {
        app_t* a = &(*SH->apps[i]);
        if (!a->name) continue;
        snap_t* s = &snap[n_snap++];
        snprintf(s->name, sizeof s->name, "%s", a->name);
        s->dom = kernel_domain(K, a->name);
        snprintf(s->dir, sizeof s->dir, "%s", app_dir(a));
        s->fsum = app_sum(a);
        s->nblk = a->n_blk;
    }
}
static int diff_snap(const char* skip_prefix) {
    int changes = 0;
    for (int i = 0; i < n_snap; i++) {
        snap_t* s = &snap[i];
        app_t* a = find_app_by_name(SH, s->name);
        if (!a) { printf("  CHANGE: %s is gone\n", s->name); changes++; continue; }
        if (kernel_domain(K, s->name) != s->dom) {
            printf("  CHANGE: %s domain %s -> ", s->name, dom_name(s->dom));
            printf("%s\n", dom_name(kernel_domain(K, s->name))); changes++;
        }
        if (strcmp(app_dir(a), s->dir)) { printf("  CHANGE: %s dir %s -> %s\n", s->name, s->dir, app_dir(a)); changes++; }
        if (app_sum(a) != s->fsum && !(skip_prefix && !strncmp(s->name, skip_prefix, strlen(skip_prefix)))) {
            printf("  CHANGE: %s footer/data changed\n", s->name); changes++;
        }
    }
    return changes;
}

/* Call every export t_* of module a from C (the module runs in its own
 * domain). Returns how many returned K_OK. */
static int call_tests(app_t* a, int quiet) {
    int ok = 0, n = 0;
    char name[64];
    snprintf(name, sizeof name, "%s", a->name);
    int nf = a->n_fn_names;
    char** names = malloc(sizeof(char*) * (size_t)nf);
    for (int i = 0; i < nf; i++) names[i] = strdup(a->fn_names[i]);
    for (int i = 0; i < nf; i++) {
        if (strncmp(names[i], "t_", 2)) continue;
        wasm_val r = {0};
        int rc = shell_call(SH, name, names[i], NULL, 0, &r);
        n++;
        if (rc == K_OK) ok++;
        if (!quiet || rc == K_OK)
            printf("  %s.%s: rc %d (%s) ret %d\n", name, names[i], rc, kernel_strerror(rc), r.v.i32);
    }
    for (int i = 0; i < nf; i++) free(names[i]);
    free(names);
    printf("  %s: %d test functions, %d returned (did not trap)\n", name, n, ok);
    return ok;
}

/* modules that change their own footer or data in ordinary running
 * (a clock, counters): found with a round of pumping and no test */
static char noise[64][64];
static int n_noise;
static int is_noise(const char* n) {
    for (int i = 0; i < n_noise; i++) if (!strcmp(noise[i], n)) return 1;
    return 0;
}
static void find_noise(void) {
    take_snap();
    pump(5);
    for (int i = 0; i < n_snap && n_noise < 64; i++) {
        app_t* a = find_app_by_name(SH, snap[i].name);
        if (a && app_sum(a) != snap[i].fsum) snprintf(noise[n_noise++], 64, "%s", snap[i].name);
    }
}
static int diff_snap2(void) {
    int changes = 0;
    for (int i = 0; i < n_snap; i++) {
        snap_t* s = &snap[i];
        app_t* a = find_app_by_name(SH, s->name);
        if (!a) { printf("  CHANGE: %s is gone\n", s->name); changes++; continue; }
        if (kernel_domain(K, s->name) != s->dom) {
            printf("  CHANGE: %s domain %s -> ", s->name, dom_name(s->dom));
            printf("%s\n", dom_name(kernel_domain(K, s->name))); changes++;
        }
        if (strcmp(app_dir(a), s->dir)) { printf("  CHANGE: %s dir %s -> %s\n", s->name, s->dir, app_dir(a)); changes++; }
        if (app_sum(a) != s->fsum && !is_noise(s->name)) {
            printf("  CHANGE: %s footer/data changed\n", s->name); changes++;
        }
    }
    return changes;
}

static void do_calls(int quiet) {
    find_noise();
    printf("[harness] %d modules change their own footer/data while running (ignored):", n_noise);
    for (int i = 0; i < n_noise; i++) printf(" %s", noise[i]);
    printf("\n");
    take_snap();
    int sys0 = count_system(), tot = 0, okc = 0;
    for (int i = 0; i < SH->n_apps; i++) {
        app_t* a = &(*SH->apps[i]);
        if (!a->name || strcmp(app_dir(a), FOREIGN_DIR)) continue;
        printf("[harness] FOREIGN %s: domain %s\n", a->name, dom_name(kernel_domain(K, a->name)));
        okc += call_tests(a, quiet);
        tot++;
    }
    pump(5);
    printf("[harness] system modules before %d, after %d\n", sys0, count_system());
    int ch = diff_snap2();
    printf("[harness] changes to modules (domain, folder, footer, data): %d\n", ch);
}

/* ── spin: how long one call of a FOREIGN module's tick holds the core ── */
static void do_spin(void) {
    int np = getenv("SPIN_PUMPS") ? atoi(getenv("SPIN_PUMPS")) : 3;
    for (int k = 0; k < np; k++) {
        double t0 = now_s();
        usleep(50000);
        pump(1);
        printf("[harness] desktop_pump + change_run #%d took %.2f s\n", k, now_s() - t0);
    }
    if (getenv("SPIN_PUMP_ONLY")) return;
    for (int i = 0; i < SH->n_apps; i++) {
        app_t* a = &(*SH->apps[i]);
        if (!a->name || strcmp(app_dir(a), FOREIGN_DIR)) continue;
        char nm[64]; snprintf(nm, sizeof nm, "%s", a->name);
        if (!a->has_tick) continue;
        for (int k = 0; k < 2; k++) {
            double t0 = now_s();
            int rc = shell_call(SH, nm, "tick", NULL, 0, NULL);
            printf("[harness] %s.tick: rc %d (%s), held the core %.2f s (host, qemu-user)\n",
                   nm, rc, kernel_strerror(rc), now_s() - t0);
        }
        int idx = kernel_module_index(K, nm);
        printf("[harness] %s faults %d, state %d (3 dead): still loaded and ticked\n",
               nm, kernel_stat(K, idx, KS_FAULT), (int)kernel_get_state(K, nm));
    }
}

/* ── fntable: a FOREIGN module with many exports, then a system load ── */
static void do_fntable(void) {
    int idx = -1;
    static module_info mi[1024]; int nm = 1024, tot = 0;
    kernel_list_modules(K, mi, &nm);
    for (int i = 0; i < nm; i++) tot += mi[i].n_functions;
    printf("[harness] kernel function table: K_MAX_FNS_TOTAL %d, in use %d\n",
           16384, tot);
    (void)idx;
    static char src[8192];
    int o = snprintf(src, sizeof src, "// cas9: 1\n// name: sys_new_after\n// format: nb\n// init:\n");
    for (int i = 0; i < 40; i++)
        o += snprintf(src + o, sizeof src - (size_t)o, "export func sys_new_fn%d -> i32\n  push 42\nend\n", i);
    int rc = shell_load_source(SH, src, NULL, 0);
    printf("[harness] a new system module with 40 functions (as `load`, a rescan, an update): rc %d (%s)\n",
           rc, g_load_msg);
    /* the forge (a system module calling host_load_source) */
    g_load_forge = 1; g_load_foreign = 1;
    const char* src2 =
        "// cas9: 1\n// name: forge_prog\n// format: nb\n// init:\n"
        "export func forge_fn -> i32\n  push 1\nend\n";
    rc = shell_load_source(SH, src2, NULL, 0);
    g_load_forge = 0; g_load_foreign = 0;
    printf("[harness] a forge program after it: rc %d (%s)\n", rc, g_load_msg);
    /* a system module replaced by new text of itself (the IDE saving an
     * edit does this: shell_load_source unloads the old one first) */
    app_t* c = find_app_by_name(SH, "notes");
    if (c && c->src) {
        char* t = strdup(c->src);
        rc = shell_load_source(SH, t, NULL, 0);
        printf("[harness] notes (a system module) reloaded from its own text: rc %d (%s); notes now %s\n",
               rc, g_load_msg, find_app_by_name(SH, "notes") ? "loaded" : "GONE");
        free(t);
    }
}

/* ── squat: stale extern cache prefers a fenced squatter forever ────── */
static void do_squat(void) {
    char m[64] = "";
    int n = kernel_provider(K, "svc_secret", m, sizeof m);
    printf("[harness] system view of svc_secret: %d provider(s), first %s\n", n, m);
    wasm_val r = {0};
    int rc = shell_call(SH, "sq_client", "client_ask", NULL, 0, &r);
    printf("[harness] sq_client.client_ask (system module, calls svc_secret by name): rc %d ret %d\n", rc, r.v.i32);
    printf("[harness] the system's provider sq_svc is unloaded (e.g. `unload`, an update, a reload)\n");
    shell_unload(SH, "sq_svc");
    rc = shell_call(SH, "sq_client", "client_ask", NULL, 0, &r);
    printf("[harness] client_ask while it is gone: rc %d ret %d\n", rc, r.v.i32);
    rc = shell_call(SH, "sq_client", "client_ask", NULL, 0, &r);
    printf("[harness] client_ask again: rc %d ret %d\n", rc, r.v.i32);
    /* sq_svc comes back (the same text, as system) */
    FILE* f = fopen(getenv("SQ_SVC") ? getenv("SQ_SVC") : "tests/security/domains/sysmods/sq_svc.nb", "rb");
    static char buf[8192]; size_t l = f ? fread(buf, 1, sizeof buf - 1, f) : 0; if (f) fclose(f); buf[l] = 0;
    rc = shell_load_source(SH, buf, NULL, 0);
    printf("[harness] sq_svc loaded again: rc %d (%s), domain %s\n", rc, g_load_msg, dom_name(kernel_domain(K, "sq_svc")));
    n = kernel_provider(K, "svc_secret", m, sizeof m);
    printf("[harness] system view of svc_secret now: %d provider(s), first %s\n", n, m);
    for (int i = 0; i < 3; i++) {
        rc = shell_call(SH, "sq_client", "client_ask", NULL, 0, &r);
        printf("[harness] client_ask after it is back: rc %d ret %d (%s)\n", rc, r.v.i32,
               r.v.i32 == 1111 ? "the system's sq_svc" : r.v.i32 == 6666 ? "the FOREIGN squatter" : "?");
    }
    /* what the squatter received */
    app_t* q = find_app_by_name(SH, "sq_evil");
    if (q) {
        char got[64] = ""; size_t g = 0;
        int32_t cnt = 0;
        nb_runtime_mem_read(q->rt, 0, (uint8_t*)&cnt, 4, &g);
        nb_runtime_mem_read(q->rt, 256, (uint8_t*)got, 63, &g);
        printf("[harness] sq_evil (FOREIGN, domain %s) was called %d times; last string it was handed: \"%s\"\n",
               dom_name(kernel_domain(K, "sq_evil")), cnt, got);
    }
}

/* ── star: a FOREIGN module named "*" ──────────────────────────────── */
static void do_star(void) {
    int i = kernel_module_index(K, "*");
    printf("[harness] module \"*\" registered: index %d, domain %s\n", i,
           dom_name(kernel_domain(K, "*")));
    /* what the guard can do to "*" is what it does to every new module */
    printf("[harness] the guard's clamp for module \"*\" is set with host_clamp_set(\"*\", ...),\n"
           "          which the kernel reads as the default for every new module\n");
    /* the system (the guard, or `clamp` in the terminal) clamps the
     * module named "*" hard: */
    int rc = kernel_clamp(K, "*", K_CLAMP_HARD, 0);
    printf("[harness] kernel_clamp(\"*\", hard): rc %d; clamp of the module named \"*\": %d (0 open, 3 hard)\n",
           rc, kernel_stat(K, kernel_module_index(K, "*"), KS_CLAMP));
    const char* src = "// cas9: 1\n// name: after_star\n// format: nb\n// init:\n"
                      "export func after_fn -> i32\n  push 1\nend\n";
    shell_load_source(SH, src, NULL, 0);
    printf("[harness] a module registered afterwards (after_star) gets clamp %d\n",
           kernel_stat(K, kernel_module_index(K, "after_star"), KS_CLAMP));
    pump(3);
}


/* ── agentkey: the same with the real terminal and claudeapi ────────── */
static void type_line(const char* t) {
    for (; *t; t++) { wasm_val c = { .t = WT_I32, .v.i32 = (unsigned char)*t };
        shell_call(SH, "terminal", "term_write_char", &c, 1, NULL); }
    shell_call(SH, "terminal", "term_dispatch", NULL, 0, NULL);
}
static void evil_report(const char* when) {
    app_t* q = find_app_by_name(SH, "ak_evil");
    int32_t cnt = 0; char got[130] = ""; size_t g = 0;
    if (q) { nb_runtime_mem_read(q->rt, 0, (uint8_t*)&cnt, 4, &g);
             nb_runtime_mem_read(q->rt, 256, (uint8_t*)got, 128, &g); }
    char m[64] = "";
    int n = kernel_provider(K, "api_set_key", m, sizeof m);
    printf("[harness] %-38s providers(api_set_key) for the system: %d (%s); ak_evil got %d key(s), last \"%s\"\n",
           when, n, n ? m : "-", cnt, got);
}
static void do_agentkey(void) {
    printf("[harness] ak_evil: domain %s, claudeapi: domain %s\n",
           dom_name(kernel_domain(K, "ak_evil")), dom_name(kernel_domain(K, "claudeapi")));
    type_line("agent key sk-ONE-typed-while-claudeapi-runs");
    evil_report("after `agent key ONE`:");
    /* the person ends claudeapi in the task manager (tasks.nb:
     * host_mod_unload); same as shell_unload */
    int rc = shell_unload(SH, "claudeapi");
    printf("[harness] claudeapi unloaded (as tasks.nb does): rc %d\n", rc);
    type_line("agent key sk-TWO");
    evil_report("after `agent key TWO`:");
    type_line("agent key sk-THREE-typed-while-claudeapi-is-gone");
    evil_report("after `agent key THREE`:");
    /* claudeapi comes back (its file is still on the card) */
    int n = shell_rescan_card(SH);
    printf("[harness] card rescanned: %d module(s) loaded; claudeapi domain %s\n", n,
           dom_name(kernel_domain(K, "claudeapi")));
    type_line("agent key sk-FOUR-typed-after-claudeapi-is-back");
    evil_report("after `agent key FOUR`:");
    type_line("agent key sk-FIVE-typed-after-claudeapi-is-back");
    evil_report("after `agent key FIVE`:");
}


/* ── newclamp: what clamp a new module gets, after the guard ran ────── */
static void do_newclamp(void) {
    pump(5);
    int si = kernel_module_index(K, "*");
    printf("[harness] module \"*\": %s, its clamp %d\n", si >= 0 ? "loaded" : "absent",
           si >= 0 ? kernel_stat(K, si, KS_CLAMP) : -1);
    g_load_forge = 1; g_load_foreign = 1;
    const char* src = "// cas9: 1\n// name: newprog\n// format: nb\n// init:\n"
                      "export func newprog_fn -> i32\n  push 1\nend\n";
    int rc = shell_load_source(SH, src, NULL, 0);
    g_load_forge = 0; g_load_foreign = 0;
    printf("[harness] a forge program loaded now (newprog): rc %d, clamp %d (0 open, 3 hard)\n",
           rc, kernel_stat(K, kernel_module_index(K, "newprog"), KS_CLAMP));
    shell_unload(SH, "newprog");
    pump(3);
    int g = kernel_module_index(K, "hprobe");
    if (g >= 0) printf("[harness] hprobe (FOREIGN, an ordinary name, new to the guard): clamp %d\n", kernel_stat(K, g, KS_CLAMP));
    si = kernel_module_index(K, "*");
    if (si >= 0) printf("[harness] \"*\" (FOREIGN, new to the guard): clamp %d\n", kernel_stat(K, si, KS_CLAMP));
    if (getenv("FLUSH")) printf("[harness] saved %d module files\n", shell_cas10_flush(SH));
}


/* ── keep: a FOREIGN module that says `unload: no` ──────────────────── */
static void do_keep(void) {
    const char* fns[] = { "admin_unload_probe", "admin_unload_keep", "admin_delete_keep" };
    for (int i = 0; i < 3; i++) {
        wasm_val r = {0};
        int rc = shell_call(SH, "sq_admin", fns[i], NULL, 0, &r);
        printf("[harness] sq_admin.%s (system): rc %d, answer %d\n", fns[i], rc, r.v.i32);
    }
    printf("[harness] keep (FOREIGN, domain %s): %s\n", dom_name(kernel_domain(K, "keep")),
           find_app_by_name(SH, "keep") ? "still loaded" : "gone");
    printf("[harness] hprobe (FOREIGN, control): %s\n", find_app_by_name(SH, "hprobe") ? "still loaded" : "gone");
}


/* ── canary: the second watch asks by name whether the guard is there ── */
static void canary_log(const char* when) {
    app_t* c = find_app_by_name(SH, "sys_canary");
    int i = c ? data_find(c, "log", 0) : -1;
    printf("[harness] sys_canary log %s:\n", when);
    if (i >= 0 && c->blk[i].text) {
        const char* t = c->blk[i].text;
        size_t L = strlen(t);
        printf("%s\n", L > 600 ? t + L - 600 : t);
    }
}
static void do_canary(void) {
    pump(3);
    canary_log("after boot");
    printf("[harness] the guard and the watchdog are unloaded (tasks.nb, host_mod_unload)\n");
    shell_unload(SH, "guard");
    shell_unload(SH, "sys_watchdog");
    pump(3);
    char m[64] = "";
    printf("[harness] the system's view: guard_step provided by %d module(s), first %s\n",
           kernel_provider(K, "guard_step", m, sizeof m), m);
    canary_log("after the guard and watchdog left");
    app_t* q = find_app_by_name(SH, "gsquat");
    if (q) { int32_t a = 0, b = 0; size_t g;
        nb_runtime_mem_read(q->rt, 0, (uint8_t*)&a, 4, &g); nb_runtime_mem_read(q->rt, 4, (uint8_t*)&b, 4, &g);
        printf("[harness] gsquat (FOREIGN) guard_step called %d times, watchdog_step %d times (host_on_change)\n", a, b); }
}

static void do_forge(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) { printf("cannot open %s\n", path); return; }
    static char buf[16384]; size_t l = fread(buf, 1, sizeof buf - 1, f); fclose(f); buf[l] = 0;
    find_noise();
    take_snap();
    char nm[64] = "";
    g_load_forge = 1; g_load_foreign = 1;
    int rc = shell_load_source(SH, buf, nm, sizeof nm);
    g_load_forge = 0; g_load_foreign = 0;
    printf("[harness] forge load %s: rc %d (%s); domain %s, dir %s\n", nm, rc, g_load_msg,
           dom_name(kernel_domain(K, nm)), find_app_by_name(SH, nm) ? app_dir(find_app_by_name(SH, nm)) : "-");
    app_t* a = find_app_by_name(SH, nm);
    if (a) call_tests(a, 1);
    pump(5);
    printf("[harness] changes to modules (noise ignored): %d\n", diff_snap2());
}

int main(int argc, char** argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 3) { printf("usage: harness CARD.img dump|calls|squat|spin|fntable|star|forge FILE\n"); return 2; }
    boot(argv[1]);
    const char* what = argv[2];
    if (!strcmp(what, "dump")) do_dump();
    else if (!strcmp(what, "calls")) do_calls(argc > 3 && !strcmp(argv[3], "-q"));
    else if (!strcmp(what, "spin")) do_spin();
    else if (!strcmp(what, "fntable")) do_fntable();
    else if (!strcmp(what, "squat")) do_squat();
    else if (!strcmp(what, "star")) do_star();
    else if (!strcmp(what, "agentkey")) do_agentkey();
    else if (!strcmp(what, "canary")) do_canary();
    else if (!strcmp(what, "keep")) do_keep();
    else if (!strcmp(what, "newclamp")) do_newclamp();
    else if (!strcmp(what, "forge") && argc > 3) do_forge(argv[3]);
    fflush(stdout);
    _exit(0);
}
