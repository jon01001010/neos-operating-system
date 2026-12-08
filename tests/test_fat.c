/* test_fat.c — exercise fs/fat.c against a FAT image file.
 *
 * usage: test_fat IMAGE
 * The image must hold MODULES/HELLO.NB with the text "hello\n" and
 * MODULES/LONGNAME~1 style entries are allowed. The test rewrites files
 * larger and smaller, creates new ones, creates a directory, and reads
 * everything back, and deletes files (one with a long name). The caller
 * then runs fsck.vfat on the image and checks the long-named file is gone.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fat.h"

static FILE* img;
static int rd(void* c, uint64_t lba, uint32_t n, void* b) {
    (void)c; fseek(img, (long)(lba * 512), SEEK_SET);
    return fread(b, 512, n, img) == n ? 0 : -1;
}
static int wr(void* c, uint64_t lba, uint32_t n, const void* b) {
    (void)c; fseek(img, (long)(lba * 512), SEEK_SET);
    return fwrite(b, 512, n, img) == n ? 0 : -1;
}

static int fails, n_listed;
static void check(const char* what, int ok) {
    if (!ok) fails++;
    printf("  %-44s %s\n", what, ok ? "OK" : "FAIL");
}
static int count_cb(void* u, const char* name, uint32_t size) {
    (void)u; (void)name; (void)size; n_listed++; return 0;
}
/* The short alias of the file whose contents are "long name\n" (11 bytes). */
static char alias[16];
static int alias_cb(void* u, const char* name, uint32_t size) {
    (void)u;
    if (size == 10 && strchr(name, '~')) snprintf(alias, sizeof alias, "%s", name);
    return 0;
}

static uint8_t big[70000], back[80000];

static int roundtrip(fat_fs* fs, const char* dir, const char* name, uint32_t len, int seed) {
    for (uint32_t i = 0; i < len; i++) big[i] = (uint8_t)(' ' + (i * 7 + seed) % 90);
    if (fat_write(fs, dir, name, big, len) != 0) return 0;
    uint32_t got = 0;
    if (fat_read(fs, dir, name, back, sizeof(back), &got) != 0) return 0;
    return got == len && memcmp(big, back, len) == 0;
}

int main(int argc, char** argv) {
    if (argc < 2 || !(img = fopen(argv[1], "r+b"))) { printf("cannot open image\n"); return 2; }
    pi_block_dev dev = { rd, wr, NULL, 0 };
    fat_fs fs;
    if (argc > 2 && !strcmp(argv[2], "--why")) {      /* fat_why's words only */
        char why[120];
        int rc = fat_why(&dev, why, sizeof why);
        printf("why: %d %s\n", rc, why);
        return 0;
    }
    if (fat_mount(&fs, &dev) != 0) { printf("mount failed\n"); return 1; }
    printf("FAT%d, %u clusters of %u bytes\n", fs.bits, fs.n_clusters, fs.spc * 512);

    uint32_t len = 0;
    check("read existing file",
          fat_read(&fs, "MODULES", "HELLO.NB", back, sizeof(back), &len) == 0 &&
          len == 6 && memcmp(back, "hello\n", 6) == 0);
    check("missing file reported", fat_read(&fs, "MODULES", "NOPE.NB", back, sizeof(back), &len) == -1);
    n_listed = 0;
    check("list directory", fat_list(&fs, "MODULES", count_cb, NULL) == 0 && n_listed >= 2);

    check("grow an existing file",        roundtrip(&fs, "MODULES", "HELLO.NB", 33000, 1));
    check("shrink it",                    roundtrip(&fs, "MODULES", "HELLO.NB", 900, 2));
    check("grow again",                   roundtrip(&fs, "MODULES", "HELLO.NB", 65000, 3));
    check("exact cluster multiple",       roundtrip(&fs, "MODULES", "HELLO.NB", fs.spc * 512 * 2, 4));
    check("empty file",                   roundtrip(&fs, "MODULES", "HELLO.NB", 0, 5));

    /* ranges of a file over several clusters, at awkward places */
    {
        static uint8_t big[70000], part[9000];
        for (uint32_t i = 0; i < sizeof big; i++) big[i] = (uint8_t)(i * 31 + (i >> 8));
        int ok = fat_write(&fs, "MODULES", "RANGE.NB", big, sizeof big) == 0;
        uint32_t offs[] = { 0, 1, 511, 512, 513, fs.spc * 512 - 3, fs.spc * 512, 40000, 69990 };
        uint32_t lens[] = { 1, 700, 2, 512, 4000, 9, 8999, 6000, 50 };
        for (int k = 0; ok && k < 9; k++) {
            uint32_t got = 0, size = 0;
            ok = fat_read_at(&fs, "MODULES", "RANGE.NB", offs[k], part, lens[k], &got, &size) == 0 &&
                 size == sizeof big;
            uint32_t want = offs[k] + lens[k] > sizeof big ? (uint32_t)sizeof big - offs[k] : lens[k];
            ok = ok && got == want && memcmp(part, big + offs[k], got) == 0;
        }
        uint32_t got = 7;
        ok = ok && fat_read_at(&fs, "MODULES", "RANGE.NB", 70000, part, 10, &got, NULL) == 0 && got == 0;
        check("read ranges of a file", ok);
    }
    /* a file built by appending pieces of awkward sizes, across sectors
     * and clusters, the first append making it */
    {
        static uint8_t want[90000], back[90000];
        uint32_t sizes[] = { 1, 510, 1, 512, 513, 3, fs.spc * 512, 7000, 100, fs.spc * 512 * 3 + 5, 20000, 9 };
        uint32_t total = 0;
        int ok = 1;
        for (int k = 0; ok && k < 12; k++) {
            for (uint32_t i = 0; i < sizes[k]; i++) want[total + i] = (uint8_t)((total + i) * 7 + k);
            ok = fat_append(&fs, "MODULES", "APPEND.NB", want + total, sizes[k]) == 0;
            total += sizes[k];
        }
        uint32_t len = 0;
        ok = ok && fat_read(&fs, "MODULES", "APPEND.NB", back, sizeof back, &len) == 0 && len == total &&
             memcmp(back, want, total) == 0;
        check("a file appended a piece at a time", ok);
        ok = fat_append(&fs, "NEWDIR", "A.TXT", (const uint8_t*)"ab", 2) == 0 &&
             fat_append(&fs, "NEWDIR", "A.TXT", (const uint8_t*)"cd", 2) == 0 &&
             fat_read(&fs, "NEWDIR", "A.TXT", back, sizeof back, &len) == 0 && len == 4 && !memcmp(back, "abcd", 4);
        check("append makes the folder and the file", ok);
        /* parts of it written over in place, across sectors and clusters */
        uint32_t offs[] = { 0, 511, 512, 1000, fs.spc * 512 - 3, total - 700 }, lens[] = { 3, 2, 512, 6000, 9, 700 };
        ok = 1;
        for (int k = 0; ok && k < 6; k++) {
            for (uint32_t i = 0; i < lens[k]; i++) want[offs[k] + i] = (uint8_t)(i * 31 + k + 5);
            ok = fat_write_at(&fs, "MODULES", "APPEND.NB", offs[k], want + offs[k], lens[k]) == 0;
        }
        ok = ok && fat_read(&fs, "MODULES", "APPEND.NB", back, sizeof back, &len) == 0 && len == total &&
             memcmp(back, want, total) == 0;
        check("parts written over in place, the size the same", ok);
        check("past the end refused, the file kept",
              fat_write_at(&fs, "MODULES", "APPEND.NB", total - 2, want, 3) == -1 &&
              fat_read(&fs, "MODULES", "APPEND.NB", back, sizeof back, &len) == 0 && len == total);
    }
    check("create a new file",            roundtrip(&fs, "MODULES", "NEW1.NB", 5000, 6));
    check("new file exists",              fat_exists(&fs, "MODULES", "NEW1.NB"));
    check("create a file in the root",    roundtrip(&fs, "", "ROOTFILE.TXT", 1234, 7));
    check("create a directory and file",  roundtrip(&fs, "FRESH", "A.NB", 4000, 8));
    int ok = 1;
    char name[16];
    for (int i = 0; i < 70 && ok; i++) {          /* forces the directory to grow */
        snprintf(name, sizeof(name), "M%03d.NB", i);
        ok = roundtrip(&fs, "FRESH", name, 300 + (uint32_t)i * 37, i);
    }
    check("70 files in one directory", ok);
    ok = 1;
    for (int i = 0; i < 70 && ok; i += 9) {
        snprintf(name, sizeof(name), "M%03d.NB", i);
        ok = fat_read(&fs, "FRESH", name, back, sizeof(back), &len) == 0 && len == 300 + (uint32_t)i * 37;
    }
    check("they read back", ok);
    check("other file untouched",
          fat_read(&fs, "MODULES", "KEEP.NB", back, sizeof(back), &len) == 0 &&
          len == 11 && memcmp(back, "keep me ok\n", 11) == 0);

    /* Deleting. */
    check("delete a file",                fat_delete(&fs, "MODULES", "NEW1.NB") == 0);
    check("it is gone",                   !fat_exists(&fs, "MODULES", "NEW1.NB") &&
                                          fat_read(&fs, "MODULES", "NEW1.NB", back, sizeof(back), &len) == -1);
    check("deleting it again fails",      fat_delete(&fs, "MODULES", "NEW1.NB") == -1);
    check("a missing file cannot be deleted", fat_delete(&fs, "MODULES", "NOPE.NB") == -1);
    check("a directory is not deleted",   fat_delete(&fs, "", "FRESH") == -1);
    check("create it again",              roundtrip(&fs, "MODULES", "NEW1.NB", 9000, 9));
    check("delete a large file",          roundtrip(&fs, "FRESH", "BIG.NB", 65000, 10) &&
                                          fat_delete(&fs, "FRESH", "BIG.NB") == 0 &&
                                          !fat_exists(&fs, "FRESH", "BIG.NB"));
    ok = 1;
    for (int i = 0; i < 70 && ok; i += 2) {         /* every other file of the grown directory */
        snprintf(name, sizeof(name), "M%03d.NB", i);
        ok = fat_delete(&fs, "FRESH", name) == 0;
    }
    check("delete 35 files of one directory", ok);
    ok = 1;
    for (int i = 0; i < 70 && ok; i++) {
        snprintf(name, sizeof(name), "M%03d.NB", i);
        ok = fat_exists(&fs, "FRESH", name) == (i & 1);
    }
    check("the others stay", ok);
    check("a new file takes a freed entry", roundtrip(&fs, "FRESH", "AGAIN.NB", 3000, 11));
    alias[0] = 0;
    fat_list(&fs, "MODULES", alias_cb, NULL);
    check("delete a file with a long name", alias[0] && fat_delete(&fs, "MODULES", alias) == 0 &&
                                            !fat_exists(&fs, "MODULES", alias));
    fclose(img);
    printf("fat: %s\n", fails ? "FAILED" : "all OK");
    return fails ? 1 : 0;
}
