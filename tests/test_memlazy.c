/* test_memlazy.c: memory held in 4 KB granules, grown when first
 * touched (nb_interp.c: the low piece from 0, the high piece of the
 * strings and the bridge at the top, joined when an access needs it).
 * The same test runs as native code in make check-native
 * (NB_NATIVE_AT_LINK: every program compiled to AArch64). */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"

static const char src[] =
    "// name: lazy\n"
    "// memory: 4\n"
    "string HELLO \"hello, granules\"\n"
    "export func put\n"
    "  param a\n  param v\n"
    "  get a\n  get v\n  store\n"
    "end\n"
    "export func get -> i32\n"
    "  param a\n"
    "  get a\n  load\n"
    "end\n"
    "export func put8\n"
    "  param a\n  param v\n"
    "  get a\n  get v\n  store8\n"
    "end\n"
    "export func get8 -> i32\n"
    "  param a\n"
    "  get a\n  load8\n"
    "end\n"
    "export func hello -> i32\n"
    "  push HELLO\n  push 7\n  add\n  load8\n"
    "end\n"
    "export func grow -> i32\n"
    "  param n\n"
    "  get n\n  mem_grow\n"
    "end\n"
    "export func size -> i32\n"
    "  mem_size\n"
    "end\n"
    /* fills [a, a+n) with v, a word at a time, then sums it back */
    "export func fill -> i32\n"
    "  param a\n  param n\n  param v\n"
    "  local i\n  local s\n"
    "  push 0\n  set i\n"
    "  block\n  loop\n"
    "    get i\n  get n\n  ge\n  branch 1\n"
    "    get a\n  get i\n  add\n  get v\n  store\n"
    "    get i\n  push 4\n  add\n  set i\n"
    "    jump 0\n"
    "  end\n  end\n"
    "  push 0\n  set i\n"
    "  block\n  loop\n"
    "    get i\n  get n\n  ge\n  branch 1\n"
    "    get s\n  get a\n  get i\n  add\n  load\n  add\n  set s\n"
    "    get i\n  push 4\n  add\n  set i\n"
    "    jump 0\n"
    "  end\n  end\n"
    "  get s\n"
    "end\n";

static int g_fail;
static void ok(int cond, const char* what) {
    printf("  %-58s %s\n", what, cond ? "OK" : "FAILED");
    if (!cond) g_fail++;
}

static nb_interp_result call(nb_program* p, const char* fn, int32_t a, int32_t b, int32_t c,
                             int n, char* msg) {
    int32_t args[3] = { a, b, c };
    nb_interp_opts o;
    memset(&o, 0, sizeof o);
    nb_interp_result r = nb_interp_call(p, fn, args, n, &o);
    if (msg) snprintf(msg, 256, "%s", o.trap_msg);
    return r;
}

static nb_program* make(void) {
    nb_module* m = nb_parse(src, "lazy");
    if (!m || nb_module_error_count(m)) { printf("parse failed\n"); exit(1); }
    nb_bytecode* bc = nb_emit_bytecode(m, 1);
    if (!bc) { printf("emit failed\n"); exit(1); }
    nb_program* p = nb_program_link(bc, NULL, 0);
    if (!p) { printf("link failed\n"); exit(1); }
    nb_program_set_initial_pages(p, nb_module_meta(m)->memory);
    nb_bytecode_free(bc);
    nb_free(m);
    return p;
}

static size_t g_room_left = (size_t)-1;
static int room(size_t add) {
    if (add > g_room_left) return -1;
    g_room_left -= add;
    return 0;
}

/* a state store in RAM (set aside) */
static uint8_t g_st[4 * 1024 * 1024];
static size_t g_st_n, g_st_at;
static int st_write(void* u, void* b, size_t n) {
    (void)u;
    if (g_st_n + n > sizeof g_st) return -1;
    memcpy(g_st + g_st_n, b, n); g_st_n += n;
    return 0;
}
static int st_read(void* u, void* b, size_t n) {
    (void)u;
    if (g_st_at + n > g_st_n) return -1;
    memcpy(b, g_st + g_st_at, n); g_st_at += n;
    return 0;
}

int main(void) {
    char msg[256];
    printf("memlazy: memory in 4 KB granules, grown when touched\n");
    nb_program* p = make();
    size_t held0 = nb_program_mem_held(p);
    ok(nb_program_mem_size(p) == 4 * 65536, "the address space is the declared 4 pages");
    ok(held0 == 4096, "at load only the strings' granule is held");
    ok(call(p, "hello", 0, 0, 0, 0, NULL).value == 'g', "a string constant reads right");
    ok(call(p, "get", 100000, 0, 0, 1, NULL).value == 0 && nb_program_mem_held(p) == held0 + 102400,
       "a read far up grows the low piece to it (4 KB granules)");

    nb_program_free(p);
    p = make();
    call(p, "put", 16, 1234, 0, 2, NULL);
    ok(nb_program_mem_held(p) == 4096 + 4096, "a write near 0 holds one granule more");
    for (int i = 0; i < 64; i++) call(p, "put", 4096 * i + 8, i * 7 + 1, 0, 2, NULL);
    int good = 1;
    for (int i = 0; i < 64; i++) good &= call(p, "get", 4096 * i + 8, 0, 0, 1, NULL).value == i * 7 + 1;
    good &= call(p, "get", 16, 0, 0, 1, NULL).value == 1234;
    ok(good, "growing a granule at a time keeps every value (block moved)");
    nb_interp_result r = call(p, "fill", 180000, 40000, 0x5a5a5a5a, 3, msg);
    ok(!r.trapped && r.value == (int32_t)(10000u * 0x5a5a5a5au), "a loop writing 40 KB far up, then reading it");
    ok(call(p, "get", 262144 - 16384 + 100, 0, 0, 1, NULL).value == 0, "the bridge reads zero before use");
    call(p, "put", 262144 - 16384 + 100, 77, 0, 2, NULL);
    ok(call(p, "get", 262144 - 16384 + 100, 0, 0, 1, NULL).value == 77, "the bridge (high piece) keeps a value");
    ok(call(p, "hello", 0, 0, 0, 0, NULL).value == 'g', "the strings still read right");
    r = call(p, "put", 262144 - 2, 1, 0, 2, msg);
    ok(r.trapped && strstr(msg, "store OOB at 0x3fffe"), "a word across the end of the address space traps");
    r = call(p, "get", 262144, 0, 0, 1, msg);
    ok(r.trapped && strstr(msg, "load OOB at 0x40000"), "past the declared pages traps as before");

    /* the gap between the pieces, and pages grown later: one piece */
    size_t before = nb_program_mem_held(p);
    ok(call(p, "grow", 2, 0, 0, 1, NULL).value == 4 && call(p, "size", 0, 0, 0, 0, NULL).value == 6,
       "mem_grow adds address space (old size 4, now 6)");
    ok(nb_program_mem_held(p) == before, "and holds nothing more until touched");
    call(p, "put", 6 * 65536 - 4, 99, 0, 2, NULL);
    ok(call(p, "get", 6 * 65536 - 4, 0, 0, 1, NULL).value == 99, "a write in the new pages");
    ok(call(p, "get", 262144 - 16384 + 100, 0, 0, 1, NULL).value == 77 &&
       call(p, "hello", 0, 0, 0, 0, NULL).value == 'g' &&
       call(p, "get", 16, 0, 0, 1, NULL).value == 1234, "after the join the bridge, strings and data are kept");

    /* trim: what is unused goes back, nothing seen changes */
    call(p, "put", 6 * 65536 - 4, 0, 0, 2, NULL);
    call(p, "put", 262144 - 16384 + 100, 0, 0, 2, NULL);
    for (int i = 0; i < 10000; i++) call(p, "put", 180000 + 4 * i, 0, 0, 2, NULL);
    size_t big = nb_program_mem_held(p);
    size_t back = nb_program_mem_trim(p);
    ok(back > 0 && nb_program_mem_held(p) == big - back && nb_program_mem_held(p) <= 64 * 4096 + 4096,
       "trim gives back the all-zero granules at the end");
    good = call(p, "get", 16, 0, 0, 1, NULL).value == 1234 && call(p, "hello", 0, 0, 0, 0, NULL).value == 'g';
    for (int i = 0; i < 64; i++) {
        int at = 4096 * i + 8, want = at >= 180000 && at < 220000 ? 0 : i * 7 + 1;   /* the fill was cleared */
        good &= call(p, "get", at, 0, 0, 1, NULL).value == want;
    }
    ok(good, "after trim every value reads the same");
    call(p, "put", 6 * 65536 - 4, 5, 0, 2, NULL);
    ok(call(p, "get", 6 * 65536 - 4, 0, 0, 1, NULL).value == 5, "and it grows again");
    printf("    (held most %u KB, now %u KB)\n", (unsigned)(nb_program_mem_held_most(p) / 1024),
           (unsigned)(nb_program_mem_held(p) / 1024));
    nb_program_free(p);

    /* the device's room: growth refused is a trap that says so */
    p = make();
    g_room_left = 64 * 1024;
    nb_set_mem_room(room);
    r = call(p, "put", 200000, 1, 0, 2, msg);
    ok(r.trapped && strstr(msg, "store at 0x30d40: out of memory"), "no room on the device: a trap, said");
    r = call(p, "put", 8, 3, 0, 2, msg);
    ok(!r.trapped && call(p, "get", 8, 0, 0, 1, NULL).value == 3, "a small growth still fits");
    nb_set_mem_room(NULL);
    nb_program_free(p);

    /* a module outside the system: at most its pages, and the pool */
    p = make();
    nb_mem_pool pool = { 0, 6 };
    nb_program_set_mem_limits(p, 5, &pool);
    ok(pool.used == 4, "the pool counts the declared pages");
    ok(call(p, "grow", 2, 0, 0, 1, NULL).value == -1, "past its own most pages: refused");
    ok(call(p, "grow", 1, 0, 0, 1, NULL).value == 4 && pool.used == 5, "within it: given");
    r = call(p, "put", 5 * 65536, 1, 0, 2, msg);
    ok(r.trapped && strstr(msg, "OOB"), "a write past what it has traps");
    nb_program_free(p);
    ok(pool.used == 0, "freed: the pool given back");

    /* the host writes and reads (the bridge, host services) */
    p = make();
    static uint8_t buf[20000];
    for (int i = 0; i < (int)sizeof buf; i++) buf[i] = (uint8_t)(i * 13 + 1);
    ok(nb_program_mem_write(p, 262144 - 30000, buf, sizeof buf) == 0, "a host write across the line between the pieces");
    static uint8_t back2[20000];
    size_t got = 0;
    ok(nb_program_mem_read(p, 262144 - 30000, back2, sizeof back2, &got) == 0 && got == sizeof back2 &&
       !memcmp(buf, back2, sizeof buf), "reads back the same");
    ok(call(p, "get8", 262144 - 30000 + 19999, 0, 0, 1, NULL).value == (uint8_t)(19999 * 13 + 1),
       "and the module sees it");
    ok(nb_program_mem_write(p, 262144 - 10, buf, 11) == -1, "a host write past the end is refused");
    static const uint8_t zeros[8192];
    nb_program_free(p);
    p = make();
    size_t h = nb_program_mem_held(p);
    ok(nb_program_mem_write(p, 100000, zeros, sizeof zeros) == 0 && nb_program_mem_held(p) == h,
       "zeros written into unheld memory hold nothing");
    nb_program_free(p);

    /* a buffer in the bridge read in a loop: native code joins the two
     * pieces after NB_HOT_HITS accesses of the high one (then every
     * access is the fast one); the interpreter checks the high piece
     * inline and keeps them apart */
    p = make();
    int32_t sum = 0;
    for (int k = 0; k < 10; k++) sum = call(p, "fill", 262144 - 16384, 16000, k + 1, 3, NULL).value;
    ok(sum == 4000 * 10, "a bridged buffer read in a loop 80000 times reads right");
#ifdef NB_NATIVE_AT_LINK
    ok(nb_program_mem_held(p) >= 262144 - 16384, "native code: the pieces joined once hot");
#else
    ok(nb_program_mem_held(p) <= 24 * 1024, "interpreted: only the high piece held");
#endif
    ok(call(p, "hello", 0, 0, 0, 0, NULL).value == 'g', "and the strings read right");
    nb_program_free(p);

    /* set aside (swapcard): the state out, the program freed, a fresh
     * one built, the state back: every value as it was */
    p = make();
    for (int i = 0; i < 40; i++) call(p, "put", 4096 * i + 4, i * 3 + 7, 0, 2, NULL);
    call(p, "put", 262144 - 16384 + 40, 99, 0, 2, NULL);           /* the high piece */
    call(p, "grow", 2, 0, 0, 1, NULL);                             /* pages grown while it ran */
    call(p, "put", 5 * 65536 + 8, 55, 0, 2, NULL);                 /* joins the pieces */
    g_st_n = 0;
    ok(nb_program_state_save(p, st_write, NULL) == 0 && g_st_n > 40 * 4096, "the state written out");
    nb_program_free(p);
    p = make();
    g_st_at = 0;
    ok(nb_program_state_load(p, st_read, NULL) == 0 && g_st_at == g_st_n, "read back into a fresh program");
    good = call(p, "get", 262144 - 16384 + 40, 0, 0, 1, NULL).value == 99 &&
           call(p, "get", 5 * 65536 + 8, 0, 0, 1, NULL).value == 55 &&
           call(p, "hello", 0, 0, 0, 0, NULL).value == 'g' && nb_program_mem_size(p) == 6 * 65536;
    for (int i = 0; i < 40; i++) good &= call(p, "get", 4096 * i + 4, 0, 0, 1, NULL).value == i * 3 + 7;
    ok(good, "every value, the strings and the grown pages as they were");
    nb_program_free(p);
    /* two pieces kept apart, then read back */
    p = make();
    call(p, "put", 100, 1, 0, 2, NULL);
    call(p, "put", 262144 - 16384 + 4, 2, 0, 2, NULL);
    g_st_n = 0;
    nb_program_mem_trim(p);
    size_t held_was = nb_program_mem_held(p);
    nb_program_state_save(p, st_write, NULL);
    nb_program_free(p);
    p = make();
    g_st_at = 0;
    ok(nb_program_state_load(p, st_read, NULL) == 0 && call(p, "get", 100, 0, 0, 1, NULL).value == 1 &&
       call(p, "get", 262144 - 16384 + 4, 0, 0, 1, NULL).value == 2 && nb_program_mem_held(p) <= held_was,
       "two pieces: read back as two, nothing more held");
    /* set aside again after being read back: the same again */
    for (int round = 0; round < 3; round++) {
        nb_program_mem_trim(p);
        g_st_n = 0;
        int sv = nb_program_state_save(p, st_write, NULL);
        nb_program_free(p);
        p = make();
        g_st_at = 0;
        int ld = nb_program_state_load(p, st_read, NULL);
        if (sv || ld) printf("    round %d: save %d load %d\n", round, sv, ld);
        good = !sv && !ld && call(p, "get", 100, 0, 0, 1, NULL).value == 1 &&
               call(p, "get", 262144 - 16384 + 4, 0, 0, 1, NULL).value == 2;
        if (!good) break;
    }
    ok(good, "set aside and read back three times over");
    /* not its state: refused, nothing changed */
    g_st[0] ^= 1;
    g_st_at = 0;
    ok(nb_program_state_load(p, st_read, NULL) < 0 && call(p, "get", 100, 0, 0, 1, NULL).value == 1,
       "a state that is not this program's: refused");
    nb_program_free(p);

    printf("memlazy: %s\n", g_fail ? "FAILED" : "all passed");
    return g_fail != 0;
}
