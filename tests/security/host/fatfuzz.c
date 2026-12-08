/* fatfuzz.c — mutation fuzzer for fs/fat.c (mount, list, read, read_at,
 * exists, write, delete) on malformed FAT16/FAT32 images, under ASan.
 * The image is held in memory; a read or write past its end fails as a
 * card would. A call that runs longer than 5 s is reported as a hang.
 *
 * usage: fatfuzz SEED ITERS IMAGE      (mutations of IMAGE)
 *        fatfuzz -r IMAGE [PATCH]      (replay: IMAGE with PATCH's sectors)
 * The current mutation is kept in bin/fatfuzz.SEED.cur.patch (sector
 * number, 512 bytes, ...) before each run: the crash input when ASan or
 * the hang alarm stops the run.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include "fat.h"

static uint8_t* img;
static size_t img_n;
static uint8_t* orig;
static int dirty_n;
static uint32_t dirty[100000];
static const char* g_op = "";

static int rd(void* c, uint64_t lba, uint32_t n, void* b) {
    (void)c;
    if ((lba + n) * 512 > img_n) return -1;
    memcpy(b, img + lba * 512, (size_t)n * 512);
    return 0;
}
static int wr(void* c, uint64_t lba, uint32_t n, const void* b) {
    (void)c;
    if ((lba + n) * 512 > img_n) return -1;
    for (uint32_t i = 0; i < n && dirty_n < 100000; i++) dirty[dirty_n++] = (uint32_t)(lba + i);
    memcpy(img + lba * 512, b, (size_t)n * 512);
    return 0;
}
static void on_alarm(int s) { (void)s; fprintf(stderr, "*** HANG (>5s) in %s\n", g_op); _exit(3); }

static uint64_t rs;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (uint32_t)rs; }

static int list_cb(void* u, const char* name, uint32_t size) {
    (void)size;
    char (*names)[16] = u;
    for (int i = 0; i < 32; i++) if (!names[i][0]) { snprintf(names[i], 16, "%s", name); break; }
    return 0;
}

static uint8_t buf[1 << 20];

static void run(void) {
    pi_block_dev dev = { rd, wr, NULL, img_n / 512 };
    fat_fs fs;
    g_op = "fat_mount";
    alarm(5);
    if (fat_mount(&fs, &dev) != 0) { alarm(0); return; }
    const char* dirs[] = { "", "MODULES", "UPDATE", "FOREIGN" };
    for (int d = 0; d < 4; d++) {
        char names[32][16]; memset(names, 0, sizeof names);
        g_op = "fat_list"; fat_list(&fs, dirs[d], list_cb, names);
        for (int i = 0; i < 32 && names[i][0]; i++) {
            uint32_t len = 0, got = 0, size = 0;
            g_op = "fat_read"; fat_read(&fs, dirs[d], names[i], buf, sizeof buf, &len);
            g_op = "fat_read_at"; fat_read_at(&fs, dirs[d], names[i], 1000, buf, 70000, &got, &size);
            g_op = "fat_read_at2"; fat_read_at(&fs, dirs[d], names[i], 0, buf, sizeof buf, &got, &size);
            g_op = "fat_exists"; fat_exists(&fs, dirs[d], names[i]);
        }
        if (d == 1 && names[0][0]) {
            g_op = "fat_write existing"; fat_write(&fs, dirs[d], names[0], buf, 5000);
            g_op = "fat_delete"; fat_delete(&fs, dirs[d], names[0]);
        }
    }
    g_op = "fat_write new"; fat_write(&fs, "MODULES", "NEWMOD.NB", buf, 3000);
    g_op = "fat_write newdir"; fat_write(&fs, "FOREIGN", "X.NB", buf, 100);
    g_op = "fat_read new"; uint32_t len; fat_read(&fs, "MODULES", "NEWMOD.NB", buf, sizeof buf, &len);
    alarm(0);
}

int main(int argc, char** argv) {
    signal(SIGALRM, on_alarm);
    const char* path = argc > 2 && !strcmp(argv[1], "-r") ? argv[2] : argv[3];
    if (argc < 3) { fprintf(stderr, "usage: fatfuzz SEED ITERS IMAGE | -r IMAGE\n"); return 2; }
    FILE* f = fopen(path, "rb");
    if (!f) return 1;
    fseek(f, 0, SEEK_END); img_n = (size_t)ftell(f); rewind(f);
    img = malloc(img_n); orig = malloc(img_n);
    if (fread(img, 1, img_n, f) != img_n) return 1;
    fclose(f);
    memcpy(orig, img, img_n);
    if (!strcmp(argv[1], "-r")) {
        if (argc > 3) {         /* a patch file: (sector, 512 bytes) ... */
            FILE* pf = fopen(argv[3], "rb"); uint32_t s;
            while (pf && fread(&s, 4, 1, pf) == 1) { if (fread(img + (size_t)s * 512, 1, 512, pf) != 512) break; }
            if (pf) fclose(pf);
        }
        run(); fprintf(stderr, "replay done, no sanitizer report\n"); return 0; }
    rs = strtoull(argv[1], 0, 0) * 2654435761u + 3;
    long iters = atol(argv[2]);
    /* the sectors worth mutating: boot sector, FSInfo, FATs' first
     * sectors, the first directory sectors; found from the pristine image */
    pi_block_dev dev = { rd, wr, NULL, img_n / 512 };
    fat_fs fs0;
    if (fat_mount(&fs0, &dev) != 0) { fprintf(stderr, "image does not mount\n"); return 1; }
    uint32_t hot[64]; int nh = 0;
    hot[nh++] = fs0.part_lba; hot[nh++] = fs0.part_lba + 1; if (fs0.fsinfo_lba) hot[nh++] = fs0.fsinfo_lba;
    for (int i = 0; i < 4; i++) hot[nh++] = fs0.fat_lba + (uint32_t)i;
    hot[nh++] = fs0.fat_lba + fs0.fat_sectors;
    for (int i = 0; i < 8; i++) hot[nh++] = fs0.bits == 16 ? fs0.root_lba + (uint32_t)i : fs0.data_lba + (fs0.root_cluster - 2) * fs0.spc + (uint32_t)i;
    for (int i = 0; i < 24; i++) hot[nh++] = fs0.data_lba + (uint32_t)i * fs0.spc;   /* subdirectories, files */
    char cur[128]; snprintf(cur, sizeof cur, "tests/security/host/bin/fatfuzz.%s.cur.patch", argv[1]);
    fprintf(stderr, "FAT%d image, %d hot sectors\n", fs0.bits, nh);
    for (long it = 0; it < iters; it++) {
        int k = 1 + (int)(rnd() % 8);
        uint32_t touched[16]; int nt = 0;
        for (int m = 0; m < k; m++) {
            uint32_t s = hot[rnd() % (uint32_t)nh];
            if ((uint64_t)(s + 1) * 512 > img_n) continue;
            uint8_t* p = img + (size_t)s * 512;
            touched[nt++] = s;
            uint32_t at = rnd() % 512;
            switch (rnd() % 6) {
            case 0: p[at] = (uint8_t)rnd(); break;
            case 1: p[at] ^= (uint8_t)(1u << (rnd() % 8)); break;
            case 2: { uint32_t v = rnd(); static const uint32_t sp[] = { 0, 1, 2, 0xFFFF, 0xFFFFFFFF, 0x0FFFFFF8, 0xFFF7, 0x80000000, 3, 4 };
                      if (rnd() & 1) v = sp[rnd() % 10];
                      at &= ~3u; memcpy(p + at, &v, 4); break; }
            case 3: { at &= ~31u; p[at + 26] = (uint8_t)rnd(); p[at + 27] = (uint8_t)(rnd() % 4); break; }   /* entry cluster */
            case 4: { at &= ~31u; uint32_t v = rnd() % 4 ? rnd() % 300000 : rnd(); memcpy(p + at + 28, &v, 4); break; }  /* entry size */
            case 5: { at &= ~3u; uint32_t v = 2 + rnd() % 64; memcpy(p + at, &v, fs0.bits == 16 ? 2 : 4); break; }  /* FAT link (cycles) */
            }
        }
        /* the patch: (sector, 512 bytes) for every sector mutated */
        FILE* w = fopen(cur, "wb");
        for (int i = 0; i < nt; i++) { fwrite(&touched[i], 4, 1, w); fwrite(img + (size_t)touched[i] * 512, 1, 512, w); }
        fclose(w);
        dirty_n = 0;
        run();
        for (int i = 0; i < nt; i++) memcpy(img + (size_t)touched[i] * 512, orig + (size_t)touched[i] * 512, 512);
        for (int i = 0; i < dirty_n; i++) memcpy(img + (size_t)dirty[i] * 512, orig + (size_t)dirty[i] * 512, 512);
        if (dirty_n >= 100000) memcpy(img, orig, img_n);
    }
    fprintf(stderr, "done: %ld images, no sanitizer report\n", iters);
    return 0;
}
