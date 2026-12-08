/* hostfuzz.c — calls every host service a module can reach (every C
 * function registered with the kernel: host_sys, host_draw, host_kreg,
 * host_persist, host_clip, host_dispatch, host_cortex, ...) with hostile
 * arguments, as the running module "fz", under ASan/UBSan.
 *
 * The shell is compiled in whole (#include), so its statics are reachable.
 *
 * usage: hostfuzz SEED ITERS [ONLYFN] [module.nb ...]
 *   modules given are loaded first (their names are targets of name args)
 */
#include "../../../shell/shell_host.c"
#include <signal.h>
#include <setjmp.h>
static sigjmp_buf g_jb;
#include <sanitizer/common_interface_defs.h>

/* ── stubs for the hardware the host build has none of ── */
int mbox_call(volatile uint32_t* m) { (void)m; return -1; }
int pi_usb_describe(int i, char* o, int m) { if (i < 0 || i > 1) return -1; snprintf(o, (size_t)m, "kbd\t1234:5678"); return 0; }
void pi_sdhost_clock_info(uint32_t* a, int* b, uint32_t* c) { *a = 0; *b = 0; *c = 0; }
int pi_block_init_sdhost(pi_block_dev* o) { (void)o; return -1; }
int pi_block_init_emmc(pi_block_dev* o) { (void)o; return -1; }
int nb_program_compile_native(nb_program* p, nb_native_info* info) { (void)p; (void)info; return -1; }
void arch_watchdog(int s) { (void)s; }
void arch_restart(void) {}
void arch_halt(void) {}

static char g_cur_call[512];
static void on_death(void) { fprintf(stderr, "\n*** LAST CALL: %s\n", g_cur_call); }
static void on_alarm(int s) { (void)s; fprintf(stderr, "\n*** HANG (>%ds) in: %s\n", 5, g_cur_call); _exit(3); }

static uint64_t rs;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)rs; }

static const char* FZ_SRC =
    "// cas9: 1\n// name: fz\n// version: 1\n// category: test\n"
    "// format: nb\n// decoder: kernel\n// memory: 4\n// init:\n// public: fz_nop\n// host:\n//\n"
    "func fz_nop -> i32\n  push 0\nend\n"
    "\n// cas10: 1\n// x: 1\n// mmio: 3F000000 3F001000\n// may_delete: test folder\n// fw_tags: 10001\n";

/* addresses of interesting strings in fz's memory */
#define NSTR 32
static uint32_t g_str[NSTR];
static int g_nstr;
static size_t g_msize;

static void put_str(nb_runtime* rt, uint32_t at, const char* s, size_t n) {
    nb_runtime_mem_write(rt, at, (const uint8_t*)s, n);
    if (g_nstr < NSTR) g_str[g_nstr++] = at;
}

static void setup_mem(nb_runtime* rt, const char** names, int nn) {
    g_msize = nb_runtime_mem_size(rt);
    uint32_t at = 0x100;
#define S(x) do { put_str(rt, at, x, strlen(x) + 1); at += 0x100; } while (0)
    S("fz"); S("clock"); S("notes"); S("host_sys"); S(""); S("data"); S("changed");
    S("x"); S("mmio"); S("x\n// y"); S("source"); S("~screen"); S("may_delete");
    S("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
    S("host_cas10_get"); S("fz_nop"); S("../../x"); S("%s%s%n%n");
    for (int i = 0; i < nn && g_nstr < NSTR - 4; i++) S(names[i]);
    /* unterminated text that runs to the very end of memory */
    uint8_t tail[64]; memset(tail, 'Z', sizeof tail);
    nb_runtime_mem_write(rt, (uint32_t)(g_msize - sizeof tail), tail, sizeof tail);
    g_str[g_nstr++] = (uint32_t)(g_msize - sizeof tail);
    g_str[g_nstr++] = (uint32_t)(g_msize - 1);
#undef S
}

static int32_t pick(void) {
    uint32_t r = rnd() % 100;
    if (r < 35) return (int32_t)g_str[rnd() % g_nstr];
    static const int64_t sp[] = { 0, 1, -1, -2, 2, 3, 4, 7, 8, 16, 23, 24, 31, 32, 63, 64, 95, 96, 255, 256,
        511, 512, 1023, 1024, 4095, 4096, 4097, 8192, 16384, 32767, 32768, 32769, 65535, 65536, 65537,
        0x7fffffff, (int64_t)0x80000000, (int64_t)0x80000001, -4096, -65536, 0xffff, 0x10000 };
    if (r < 70) return (int32_t)sp[rnd() % (sizeof sp / sizeof sp[0])];
    if (r < 85) { int64_t m = (int64_t)g_msize; int64_t d[] = { m, m - 1, m - 2, m - 4, m - 8, m - 64, m + 1, m - 4096, m - 16384 }; return (int32_t)d[rnd() % 9]; }
    return (int32_t)rnd();
}

int main(int argc, char** argv) {
    if (argc < 3) { fprintf(stderr, "usage: hostfuzz SEED ITERS [ONLYFN|-] [mod.nb...]\n"); return 2; }
    rs = strtoull(argv[1], 0, 0) * 2654435761u + 1;
    long iters = atol(argv[2]);
    const char* only = argc > 3 && strcmp(argv[3], "-") ? argv[3] : NULL;
    __sanitizer_set_death_callback(on_death);
    signal(SIGALRM, on_alarm);

    shell_config cfg = {0};
    cfg.log_sink = 2;
    cfg.canvas_width = 64; cfg.canvas_height = 48;
    shell_t* sh = shell_create(&cfg);
    if (!sh) { fprintf(stderr, "shell_create failed\n"); return 1; }
    const char* names[16]; int nn = 0;
    for (int i = 4; i < argc; i++) {
        FILE* f = fopen(argv[i], "rb"); if (!f) continue;
        fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f);
        char* s = malloc((size_t)n + 1); fread(s, 1, (size_t)n, f); s[n] = 0; fclose(f);
        char nm[64]; if (source_module_name(s, nm, sizeof nm) != 0) { free(s); continue; }
        if (shell_load_nb_source(sh, nm, s) == 0 && nn < 16) names[nn++] = strdup(nm);
        free(s);
    }
    if (shell_load_nb_source(sh, "fz", FZ_SRC) != 0) { fprintf(stderr, "fz did not load\n"); return 1; }
    app_t* fz = find_app_by_name(sh, "fz");
    nb_runtime* rt = fz->rt;
    /* force memory */
    nb_runtime_mem_grow(rt, 0);
    setup_mem(rt, names, nn);
    fprintf(stderr, "fz memory %zu bytes, %d strings, %d modules loaded\n", g_msize, g_nstr, nn);

    static module_info mods[256]; int n_mods = 256;
    kernel_list_modules(sh->k, mods, &n_mods);
    static struct { char mod[64]; char fn[64]; int np; int hung; } fns[1024]; int nf = 0;
    for (int m = 0; m < n_mods; m++) {
        if (mods[m].kind == MODULE_APP) continue;
        static fn_info fi[512]; int n = 512;
        if (kernel_list_functions(sh->k, mods[m].name, fi, &n) != K_OK) continue;
        for (int f = 0; f < n && nf < 1024; f++) {
            if (only && strcmp(fi[f].name, only)) continue;
            /* these stop or reboot the machine, or run forever by design */
            if (!strcmp(fi[f].name, "host_power")) continue;
            { const char* sk = getenv("SKIP"); char pat[80]; snprintf(pat, sizeof pat, ",%s,", fi[f].name);
              if (sk) { char all[4096]; snprintf(all, sizeof all, ",%s,", sk); if (strstr(all, pat)) continue; } }
            snprintf(fns[nf].mod, 64, "%s", mods[m].name);
            snprintf(fns[nf].fn, 64, "%s", fi[f].name);
            fns[nf].np = fi[f].n_params; fns[nf].hung = 0; nf++;
        }
    }
    fprintf(stderr, "%d host functions\n", nf);
    long calls = 0;
    for (long it = 0; it < iters; it++) {
        for (int f = 0; f < nf; f++) {
            if (fns[f].hung) continue;
            wasm_val a[16], ret; int np = fns[f].np > 16 ? 16 : fns[f].np;
            char* w = g_cur_call; w += sprintf(w, "%s.%s(", fns[f].mod, fns[f].fn);
            for (int i = 0; i < np; i++) { a[i].t = WT_I32; a[i].v.i32 = pick(); w += sprintf(w, "%s%d", i ? ", " : "", a[i].v.i32); }
            sprintf(w, ")");
            if (getenv("TRACE")) fprintf(stderr, "%s\n", g_cur_call);
            g_primary_rt = rt;
            alarm(5);
            kernel_call(sh->k, fns[f].mod, fns[f].fn, a, np, &ret);
            alarm(0);
            calls++;
            /* fz must stay loaded */
            if (!find_app_by_name(sh, "fz")) {
                shell_load_nb_source(sh, "fz", FZ_SRC);
                fz = find_app_by_name(sh, "fz"); rt = fz->rt; nb_runtime_mem_grow(rt, 0);
                g_nstr = 0; setup_mem(rt, names, nn);
            }
        }
    }
    fprintf(stderr, "done: %ld calls, no sanitizer report\n", calls);
    return 0;
}
