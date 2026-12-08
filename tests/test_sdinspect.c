/* test_sdinspect.c: the SD inspector (sdinspect.nb) through the real
 * parser and interpreter, with a card played here: a top folder with a
 * file and a folder, the folder with a text file and a binary one; a
 * second volume (the watch's flash beside its TF card, "1:" folders) and
 * the status line the port leaves (host_card_status). */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"
static nb_program* P;
static char screen[40000];
static int fails;
#define CHECK(c, what) do { int ok_ = (c); printf("  %-60s %s\n", what, ok_ ? "OK" : "FAILED"); if (!ok_) fails++; } while (0)
static void rds(uint32_t a, char* out, int max) { size_t got = 0; nb_program_mem_read(P, a, (uint8_t*)out, (size_t)max, &got); out[max - 1] = 0; out[strnlen(out, (size_t)max - 1)] = 0; }
static void wr(uint32_t a, const void* s, size_t n) { nb_program_mem_write(P, a, (const uint8_t*)s, n); }
static const char* top[] = { "f KERNEL8.IMG 597544", "d MODULES", 0 };
static const char* mods[] = { "f NOTES.NB 13", "f BLOB.BIN 4", "f BIG.TXT 9000", 0 };
static const char* vol1[] = { "f FLASH.TXT 5", 0 };
static int h_list(void* u, int32_t* st, int* sp) {
    (void)u; *sp -= 4; int32_t* a = st + *sp; char dir[16]; rds((uint32_t)a[0], dir, 16);
    const char** t = !strcmp(dir, "1:") ? vol1 : dir[0] ? (!strcmp(dir, "MODULES") ? mods : 0) : top; int v = -1;
    if (t) { int n = 0; while (t[n]) n++; if (a[1] >= 0 && a[1] < n) { v = (int)strlen(t[a[1]]); wr((uint32_t)a[2], t[a[1]], (size_t)v + 1); } }
    st[(*sp)++] = v; return 0;
}
static int h_read(void* u, int32_t* st, int* sp) {
    (void)u; *sp -= 5; int32_t* a = st + *sp; char dir[16], name[16]; rds((uint32_t)a[0], dir, 16); rds((uint32_t)a[1], name, 16);
    int v = -1;
    if (!strcmp(dir, "MODULES") && !strcmp(name, "NOTES.NB")) { wr((uint32_t)a[3], "hello\n[world]", 13); v = 13; }
    if (!strcmp(dir, "MODULES") && !strcmp(name, "BIG.TXT")) { static char big[4096]; memset(big, 'a', sizeof big); for (int i = 63; i < 4096; i += 64) big[i] = '\n'; int k = a[4] < 4096 ? a[4] : 4096; wr((uint32_t)a[3], big, (size_t)k); v = k; }
    if (!strcmp(dir, "MODULES") && !strcmp(name, "BLOB.BIN")) { const uint8_t b[4] = { 0, 1, 0xAB, 0xFF }; wr((uint32_t)a[3], b, 4); v = 4; }
    st[(*sp)++] = v; return 0;
}
static int h_write(void* u, int32_t* st, int* sp) {
    (void)u; *sp -= 4; int32_t* a = st + *sp; int n = a[3] < (int)sizeof screen - 1 ? a[3] : (int)sizeof screen - 1;
    size_t got = 0; nb_program_mem_read(P, (uint32_t)a[2], (uint8_t*)screen, (size_t)n, &got); screen[n] = 0;
    st[(*sp)++] = n; return 0;
}
static int h_volume(void* u, int32_t* st, int* sp) {
    (void)u; *sp -= 3; int32_t* a = st + *sp; const char* n = a[0] == 0 ? "SD card" : a[0] == 1 ? "flash" : 0;
    int v = n ? (int)strlen(n) : -1; if (n) wr((uint32_t)a[1], n, (size_t)v + 1);
    st[(*sp)++] = v; return 0;
}
static int h_status(void* u, int32_t* st, int* sp) {
    (void)u; *sp -= 2; int32_t* a = st + *sp; const char* t = "TF card: the card is exFAT: format it FAT32.";
    wr((uint32_t)a[0], t, strlen(t) + 1); st[(*sp)++] = (int)strlen(t); return 0;
}
/* one card file that did not load (host_load_failed: -1 the count) */
static int h_loadfail(void* u, int32_t* st, int* sp) {
    (void)u; *sp -= 3; int32_t* a = st + *sp; const char* t = "big (BIG.NB): no room";
    int v = a[0] == -1 ? 1 : a[0] == 0 ? (int)strlen(t) : -1;
    if (a[0] == 0) wr((uint32_t)a[1], t, strlen(t) + 1);
    st[(*sp)++] = v; return 0;
}
static int h_zero1(void* u, int32_t* st, int* sp) { (void)u; *sp -= 1; st[(*sp)++] = 0; return 0; }
static int h_zero2(void* u, int32_t* st, int* sp) { (void)u; *sp -= 2; st[(*sp)++] = 0; return 0; }
/* the list module's rule (list.nb; tests/test_universal.c runs the module itself) */
static int h_ltap(void* u, int32_t* st, int* sp) {
    (void)u; *sp -= 3; int32_t* a = st + *sp; int r = a[0] < a[1] || a[0] - a[1] >= a[2] ? -1 : a[0] - a[1];
    st[(*sp)++] = r; return 0;
}
static int h_lkey(void* u, int32_t* st, int* sp) {
    (void)u; *sp -= 3; int32_t* a = st + *sp; int s = a[0], n = a[1], k = a[2], r;
    if (k == 13 || k == 10) r = -2; else if (k == 27) r = -3;
    else if (k == 1) r = s > 0 ? s - 1 : 0; else if (k == 2) r = s + 1 < n ? s + 1 : n - 1; else r = -1;
    st[(*sp)++] = r; return 0;
}
static void call(const char* fn, int32_t* args, int n) {
    nb_interp_opts o = { 0 }; o.instructions_max = 200000000;
    nb_interp_result r = nb_interp_call(P, fn, args, n, &o);
    if (r.trapped) { printf("  trap in %s: %s\n", fn, o.trap_msg); fails++; }
}
static void tick(void) { call("sdinspect_tick", 0, 0); }
static void click(int col, int row) { int32_t a[2] = { col, row }; call("sdinspect_click", a, 2); tick(); }
int main(int argc, char** argv) {
    if (argc < 2) return 2;
    FILE* f = fopen(argv[1], "rb"); static char src[1 << 20]; size_t n = fread(src, 1, sizeof src - 1, f); src[n] = 0; fclose(f);
    nb_module* m = nb_parse(src, argv[1]); nb_bytecode* bc = nb_emit_bytecode(m, 1);
    nb_host_binding hb[] = {
        { "host_card_list", 4, 1, h_list, 0 }, { "host_card_read", 5, 1, h_read, 0 }, { "host_data_write", 4, 1, h_write, 0 },
        { "host_providers", 1, 1, h_zero1, 0 }, { "wrap_file", 2, 1, h_zero2, 0 },
        { "host_card_volume", 3, 1, h_volume, 0 }, { "host_card_status", 2, 1, h_status, 0 },
        { "list_key", 3, 1, h_lkey, 0 }, { "list_tap", 3, 1, h_ltap, 0 },
        { "host_load_failed", 3, 1, h_loadfail, 0 },
    };
    P = nb_program_link(bc, hb, 10);
    if (!P) { printf("link failed\n"); return 1; }
    const nb_meta* meta = nb_module_meta(m); if (meta && meta->memory > 0) nb_program_set_initial_pages(P, meta->memory);
    printf("the SD inspector\n");
    /* rows: 0 the status, 1 and 2 the volume buttons (a row each), 3 and
     * 4 the files that did not load (the volume in use: top, MODULES),
     * 5 the folder, 6 [ .. ] or [ Look again ], 7 on the entries */
    tick();
    if (getenv("SHOW")) printf("%s\n---\n", screen);
    CHECK(!strncmp(screen, "TF card: the card is exFAT: format it FAT32.\n", 45), "the port's word on its card, at the top");
    CHECK(strstr(screen, "\n[> SD card: in use ]\n[ flash: not used ]\n") != 0, "a button for each volume, which one is in use, the one shown chosen");
    CHECK(strstr(screen, "\nCard files not loaded: 1\n big (BIG.NB): no room\nSD card: /\n") != 0, "the files that did not load, with why");
    CHECK(strstr(screen, "KERNEL8.IMG  597544") && strstr(screen, "MODULES/"), "the top folder: a file with its size, a folder");
    click(0, 8);
    CHECK(strstr(screen, "SD card: /MODULES") && strstr(screen, "[ .. ]") && strstr(screen, "NOTES.NB") &&
          strstr(screen, "big (BIG.NB)"), "a tap on the folder: its files (and what did not load)");
    click(0, 7);
    if (getenv("SHOW")) printf("%s\n---\n", screen);
    CHECK(strstr(screen, "NOTES.NB  13 bytes") && strstr(screen, "hello") && strstr(screen, " [world]"), "a tap on a text file: its text (a [ line kept as text)");
    click(0, 1);
    CHECK(strstr(screen, "SD card: /MODULES") != 0, "[ Back ]: the folder again");
    click(0, 8);
    CHECK(strstr(screen, "0000 00 01 AB FF") != 0, "a binary file: its bytes in hex");
    click(0, 1);
    click(0, 9);
    CHECK(strstr(screen, "BIG.TXT  9000 bytes\n[ Back ]  [ Next 4 KB ]") && strstr(screen, "aaaa"),
          "4 KB of a file: the title and buttons intact (no buffer over the strings)");
    click(1, 1);
    CHECK(strstr(screen, "from 4096") && strstr(screen, "[ Next 4 KB ]"), "[ Next 4 KB ]: the next part");
    click(0, 1); click(0, 6);
    CHECK(strstr(screen, "SD card: /\n") && strstr(screen, "KERNEL8.IMG"), "[ .. ]: the top again");
    click(0, 2);
    CHECK(strstr(screen, "[ SD card: in use ]\n[> flash: not used ]\nNot in use: the modules running were loaded from the SD card\nflash: /\n") &&
          strstr(screen, "FLASH.TXT  5") && !strstr(screen, "KERNEL8.IMG") && !strstr(screen, "BIG.NB"),
          "the second volume's button: its files (\"1:\"), said not in use");
    click(0, 1);
    CHECK(strstr(screen, "SD card: /\n") && strstr(screen, "KERNEL8.IMG"), "and back to the first");
    if (fails) printf("%s\n", screen);
    printf("%s\n", fails ? "SOME CHECKS FAILED" : "sdinspect: all checks pass");
    return fails != 0;
}
