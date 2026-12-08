/* filefuzz.c — mutation fuzzer for what the shell reads from module files
 * on the card: the Cas9 header, the Cas10 footer, data blocks (in memory
 * and lazy), the NB parser / emitter / runtime load (shell_load_nb_source),
 * the save path (compose_file) and the update merge (merge_update), under
 * ASan/UBSan.
 *
 * usage: filefuzz SEED ITERS file.nb [file.nb ...]
 *        filefuzz -r CRASHFILE [OLDFILE]   replay one input
 * With FATIMG=image (a FAT16/32 image with a MODULES folder) each input is
 * also written there as MODULES/FZ.NB, so blocks over 64 KB stay lazy and
 * are read back from the image (data_read_at, compose_file).
 * Before each input runs it is written to bin/filefuzz.SEED.cur (the crash input
 * when ASan stops the run).
 */
#include "../../../shell/shell_host.c"
#include <sanitizer/common_interface_defs.h>

int mbox_call(volatile uint32_t* m) { (void)m; return -1; }
int pi_usb_describe(int i, char* o, int m) { (void)i; (void)o; (void)m; return -1; }
void pi_sdhost_clock_info(uint32_t* a, int* b, uint32_t* c) { *a = 0; *b = 0; *c = 0; }
int pi_block_init_sdhost(pi_block_dev* o) { (void)o; return -1; }
int pi_block_init_emmc(pi_block_dev* o) { (void)o; return -1; }
int nb_program_compile_native(nb_program* p, nb_native_info* info) { (void)p; (void)info; return -1; }
void arch_watchdog(int s) { (void)s; }
void arch_restart(void) {}
void arch_halt(void) {}

static uint64_t rs;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)rs; }

static char* slurp(const char* path, size_t* n) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long l = ftell(f); rewind(f);
    char* s = malloc((size_t)l + 1);
    if (fread(s, 1, (size_t)l, f) != (size_t)l) { free(s); fclose(f); return NULL; }
    s[l] = 0; fclose(f);
    if (n) *n = (size_t)l;
    return s;
}

static const char* TOK[] = {
    "// cas10: 1\n", "// cas9: 1\n", "// data ", "// end ", "//| ", "//|", "\n", "\r\n", "\r", " ",
    "// changed: * ", "// changed: ", "block:", "// data: ", "// name: ", "// memory: ", "65536", "0",
    "-1", "-2147483648", "4294967296", "99999999999999999999", "// init: ", "// writes: ",
    "// budget: ", "// format: ", "// decoder: ", "// core: ", "// load: heavy", ":", "~", "//",
    "// public: ", "// host:\n// extern i32 ", "func ", "end\n", "param ", "local ", "push ",
    "load8", "store8", "load", "store", "call ", "block loop\n", "branch 0\n", "jump 0\n",
    "string S \"", "const C ", "memory.grow", "export ", "(i32, i32, str, buf, out)",
};
#define NTOK (int)(sizeof TOK / sizeof TOK[0])

/* one mutated copy of src (malloc'd) */
static char* mutate(const char* src, size_t n, const char* other, size_t on, size_t* outn) {
    size_t cap = n + 300000;
    char* o = malloc(cap + 1);
    memcpy(o, src, n);
    size_t len = n;
    int k = 1 + (int)(rnd() % 6);
    for (int m = 0; m < k; m++) {
        size_t at = len ? rnd() % (len + 1) : 0;
        switch (rnd() % 11) {
        case 0: if (len) o[rnd() % len] = (char)rnd(); break;
        case 1: if (len) o[rnd() % len] ^= (char)(1 << (rnd() % 8)); break;
        case 2: { /* delete a span */
            size_t l = rnd() % 64; if (at + l > len) l = len - at;
            memmove(o + at, o + at + l, len - at - l); len -= l; break; }
        case 3: case 4: case 5: { /* insert a token */
            const char* t = TOK[rnd() % NTOK]; size_t tl = strlen(t);
            if (len + tl > cap) break;
            memmove(o + at + tl, o + at, len - at); memcpy(o + at, t, tl); len += tl; break; }
        case 6: { /* duplicate a span */
            size_t from = len ? rnd() % len : 0, l = rnd() % 512; if (from + l > len) l = len - from;
            if (len + l > cap) break;
            char* tmp = malloc(l + 1); memcpy(tmp, o + from, l);
            memmove(o + at + l, o + at, len - at); memcpy(o + at, tmp, l); len += l; free(tmp); break; }
        case 7: { /* a long line of one character, or a long data line */
            size_t l = (rnd() & 1) ? rnd() % 300 : rnd() % 140000; char c = "A |/:\n"[rnd() % 6];
            if (len + l + 8 > cap) break;
            memmove(o + at + l + 5, o + at, len - at);
            memcpy(o + at, "//| ", 4); memset(o + at + 4, c, l); o[at + 4 + l] = '\n'; len += l + 5; break; }
        case 8: { /* splice from another file */
            if (!other || !on) break;
            size_t from = rnd() % on, l = rnd() % 2048; if (from + l > on) l = on - from;
            if (len + l > cap) break;
            memmove(o + at + l, o + at, len - at); memcpy(o + at, other + from, l); len += l; break; }
        case 9: { /* truncate */
            if (rnd() % 4 == 0) len = at; break; }
        case 10: { /* a data block of many even lines (a lazy one, > 64 KB) */
            if (len + 80000 > cap) break;
            char hdr[48]; int hl = snprintf(hdr, sizeof hdr, "\n// data blk%u\n", rnd() % 4);
            memmove(o + at + 80000, o + at, len - at);
            memcpy(o + at, hdr, (size_t)hl); size_t w = (size_t)hl;
            int lw = (int)(rnd() % 90) + (rnd() % 8 == 0 ? 2000 : 0);
            while (w + (size_t)lw + 6 < 80000 - 16) { memcpy(o + at + w, "//| ", 4); w += 4; memset(o + at + w, 'x', (size_t)lw); w += (size_t)lw; o[at + w++] = '\n'; }
            while (w < 80000) o[at + w++] = '\n';
            len += 80000; break; }
        }
    }
    o[len] = 0;
    *outn = len;
    return o;
}

static shell_t* g_sh;
static uint8_t* g_img; static size_t g_img_n;
static int img_rd(void* c, uint64_t lba, uint32_t n, void* b) { (void)c; if ((lba + n) * 512 > g_img_n) return -1; memcpy(b, g_img + lba * 512, (size_t)n * 512); return 0; }
static int img_wr(void* c, uint64_t lba, uint32_t n, const void* b) { (void)c; if ((lba + n) * 512 > g_img_n) return -1; memcpy(g_img + lba * 512, b, (size_t)n * 512); return 0; }
static pi_block_dev g_dev = { img_rd, img_wr, NULL, 0 };
static fat_fs g_fs;
static long g_loaded, g_merged, g_parsed, g_lazyn;

static void run_one(const char* text, const char* old) {
    /* the update side: parse, compose, merge both ways */
    app_t* a = parse_module_file(text);
    if (a) {
        int len; char* out = compose_alloc(a, &len);
        if (out) { app_t* b = parse_module_file(out); free_module_file(b); free(out); }
        free_module_file(a);
        g_parsed++;
    }
    char kept[256]; int len = 0;
    char* m = merge_update(old, text, &len, kept, sizeof kept);
    if (m) { g_merged++; char* m2 = merge_update(m, old, &len, kept, sizeof kept); free(m2); free(m); }
    m = merge_update(text, old, &len, kept, sizeof kept); free(m);
    /* the load side: the module as the card loader loads it */
    char name[64];
    if (source_module_name(text, name, sizeof name) == 0 && !find_app_by_name(g_sh, name)) {
        if (g_fat) fat_write(g_fat, "MODULES", "FZ.NB", (const uint8_t*)text, (uint32_t)strlen(text));
        g_lazy_ok = 1;
        int rc = shell_load_nb_source(g_sh, name, text);
        g_lazy_ok = 0;
        if (rc == 0) {
            g_loaded++;
            app_t* ap = find_app_by_name(g_sh, name);
            /* what a module can ask about it */
            if (ap && g_fat) snprintf(ap->fname, sizeof ap->fname, "FZ.NB");
            if (ap) {
                char* buf = malloc(400000);
                if (buf) {
                    int n = compose_file(ap, buf, 400000 - 1);
                    (void)n; free(buf);
                }
                for (int b = 0; b < ap->n_blk; b++) {
                    if (ap->blk[b].lazy) g_lazyn++;
                    char t[256];
                    data_read_at(ap, b, 0, t, sizeof t);
                    if (ap->blk[b].len > 10) data_read_at(ap, b, (uint32_t)ap->blk[b].len - 5, t, 100);
                }
            }
            shell_unload(g_sh, name);
        }
    }
}

int main(int argc, char** argv) {
    shell_config cfg = {0};
    cfg.log_sink = 2;
    cfg.canvas_width = 64; cfg.canvas_height = 48;
    freopen("/dev/null", "w", stdout);
    g_sh = shell_create(&cfg);
    if (getenv("FATIMG")) {
        size_t n; g_img = (uint8_t*)slurp(getenv("FATIMG"), &n); g_img_n = n; g_dev.total_blocks = n / 512;
        if (g_img && fat_mount(&g_fs, &g_dev) == 0) { g_fat = &g_fs; fprintf(stderr, "lazy blocks read from %s\n", getenv("FATIMG")); }
    }
    if (!g_sh) return 1;
    if (argc >= 3 && !strcmp(argv[1], "-r")) {
        char* t = slurp(argv[2], NULL);
        char* o = argc > 3 ? slurp(argv[3], NULL) : NULL;
        if (!t) return 1;
        run_one(t, o);
        fprintf(stderr, "replay done, no sanitizer report\n");
        return 0;
    }
    if (argc < 4) { fprintf(stderr, "usage: filefuzz SEED ITERS file.nb...\n"); return 2; }
    rs = strtoull(argv[1], 0, 0) * 2654435761u + 7;
    long iters = atol(argv[2]);
    int nf = argc - 3;
    char** src = calloc((size_t)nf, sizeof(char*)); size_t* sn = calloc((size_t)nf, sizeof(size_t));
    for (int i = 0; i < nf; i++) src[i] = slurp(argv[3 + i], &sn[i]);
    char cur[128], curold[140];
    snprintf(cur, sizeof cur, "tests/security/host/bin/filefuzz.%s.cur", argv[1]);
    snprintf(curold, sizeof curold, "%s.old", cur);
    for (long it = 0; it < iters; it++) {
        int f = (int)(rnd() % (unsigned)nf), g = (int)(rnd() % (unsigned)nf);
        if (!src[f]) continue;
        size_t n;
        char* t = mutate(src[f], sn[f], src[g], src[g] ? sn[g] : 0, &n);
        FILE* w = fopen(cur, "wb"); fwrite(t, 1, n, w); fclose(w);
        w = fopen(curold, "wb"); fwrite(src[f], 1, sn[f], w); fclose(w);
        run_one(t, src[f]);
        free(t);
        if (it % 500 == 0) fprintf(stderr, "it %ld: parsed %ld merged %ld loaded %ld\n", it, g_parsed, g_merged, g_loaded);
    }
    fprintf(stderr, "done: %ld inputs, parsed %ld merged %ld loaded %ld (lazy blocks %ld), no sanitizer report\n", iters, g_parsed, g_merged, g_loaded, g_lazyn);
    return 0;
}
