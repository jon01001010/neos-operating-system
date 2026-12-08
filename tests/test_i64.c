/* test_i64.c: the 64-bit number module (i64.nb) through the real parser,
 * bytecode and interpreter, every function called directly and compared
 * with C's int64_t / uint64_t: on edge values (0, 1, -1, the smallest
 * and largest, 2^31, 2^32, 2^63, every power of two and its neighbours,
 * powers of ten, every shift count 0..70 and some past it) and on
 * 100000 random pairs a function (a fixed seed; small, 32-bit and full
 * 64-bit values mixed). Text: i64_str and i64_parse both ways, and bad
 * text refused. Says how many instructions add, mul and div take.
 * usage: i64test modules/shell/i64.nb */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <inttypes.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"
static nb_program* P;
static int fails;
#define CHECK(c, what) do { int ok_ = (c); printf("  %-62s %s\n", what, ok_ ? "OK" : "FAILED"); if (!ok_) fails++; } while (0)

static long long insns;
static int32_t call(const char* fn, const int32_t* a, int n) {
    nb_interp_opts o = { 0 };
    nb_interp_result r = nb_interp_call(P, fn, a, n, &o);
    if (r.trapped) { printf("  trap in %s: %s\n", fn, o.trap_msg); fails++; exit(1); }
    insns = r.insn_count;
    return r.value;
}
static uint32_t lo(uint64_t v) { return (uint32_t)v; }
static uint32_t hi(uint64_t v) { return (uint32_t)(v >> 32); }
static uint64_t both(int32_t l) { uint32_t h = (uint32_t)call("i64_hi", 0, 0); return ((uint64_t)h << 32) | (uint32_t)l; }
/* f(a, b) with a 64-bit result */
static uint64_t c2(const char* fn, uint64_t a, uint64_t b) {
    int32_t v[4] = { (int32_t)lo(a), (int32_t)hi(a), (int32_t)lo(b), (int32_t)hi(b) };
    int32_t l = call(fn, v, 4); long long k = insns; uint64_t r = both(l); insns = k; return r;
}
/* f(a, b) with a plain result */
static int32_t p2(const char* fn, uint64_t a, uint64_t b) {
    int32_t v[4] = { (int32_t)lo(a), (int32_t)hi(a), (int32_t)lo(b), (int32_t)hi(b) };
    return call(fn, v, 4);
}
static uint64_t c1(const char* fn, uint64_t a) {
    int32_t v[2] = { (int32_t)lo(a), (int32_t)hi(a) };
    return both(call(fn, v, 2));
}
static int32_t p1(const char* fn, uint64_t a) {
    int32_t v[2] = { (int32_t)lo(a), (int32_t)hi(a) };
    return call(fn, v, 2);
}
static uint64_t sh(const char* fn, uint64_t a, int32_t c) {
    int32_t v[3] = { (int32_t)lo(a), (int32_t)hi(a), c };
    return both(call(fn, v, 3));
}

/* what C says */
static int clz64(uint64_t v) { int n = 0; if (!v) return 64; while (!(v >> 63)) { v <<= 1; n++; } return n; }
static int ctz64(uint64_t v) { int n = 0; if (!v) return 64; while (!(v & 1)) { v >>= 1; n++; } return n; }
static int pop64(uint64_t v) { int n = 0; while (v) { n += (int)(v & 1); v >>= 1; } return n; }
static uint64_t div_s(uint64_t a, uint64_t b) {
    if (!b) return 0;
    if (a == (uint64_t)INT64_MIN && b == (uint64_t)-1) return a;  /* wraps */
    return (uint64_t)((int64_t)a / (int64_t)b);
}
static uint64_t rem_s(uint64_t a, uint64_t b) {
    if (!b || b == (uint64_t)-1) return 0;
    return (uint64_t)((int64_t)a % (int64_t)b);
}

/* a fixed-seed generator (splitmix64) and a mix of sizes */
static uint64_t seed = 0x1234567887654321ull;
static uint64_t rnd(void) {
    uint64_t z = (seed += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull; z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
static uint64_t mixed(void) {
    uint64_t r = rnd();
    switch (r % 6) {
    case 0: return (uint64_t)(int64_t)((int)(rnd() % 201) - 100);   /* small, either sign */
    case 1: return (uint32_t)rnd();                                 /* 32-bit unsigned */
    case 2: return (uint64_t)(int64_t)(int32_t)rnd();               /* 32-bit signed */
    case 3: { int k = (int)(rnd() % 64); return ((uint64_t)1 << k) + (uint64_t)((int)(rnd() % 3) - 1); }
    case 4: return rnd() >> (rnd() % 64);                           /* any length */
    default: return rnd();                                          /* full 64-bit */
    }
}

static uint64_t edges[512];
static int nedge;
static void edge(uint64_t v) { for (int i = 0; i < nedge; i++) if (edges[i] == v) return; edges[nedge++] = v; }

/* one binary function against C on the edge pairs and random pairs */
typedef uint64_t (*ref2)(uint64_t, uint64_t);
static int bad_shown;
static void show(const char* fn, uint64_t a, uint64_t b, uint64_t got, uint64_t want) {
    if (bad_shown++ < 12)
        printf("    %s(0x%016" PRIx64 ", 0x%016" PRIx64 ") = 0x%016" PRIx64 ", want 0x%016" PRIx64 "\n", fn, a, b, got, want);
}
static void bin(const char* fn, ref2 f, int plain) {
    int bad = 0; long n = 0;
    for (int i = 0; i < nedge; i++)
        for (int j = 0; j < nedge; j++, n++) {
            uint64_t a = edges[i], b = edges[j], w = f(a, b);
            uint64_t g = plain ? (uint64_t)(uint32_t)p2(fn, a, b) : c2(fn, a, b);
            if (g != w) { bad++; show(fn, a, b, g, w); }
        }
    for (int i = 0; i < 100000; i++, n++) {
        uint64_t a = mixed(), b = mixed(), w = f(a, b);
        uint64_t g = plain ? (uint64_t)(uint32_t)p2(fn, a, b) : c2(fn, a, b);
        if (g != w) { bad++; show(fn, a, b, g, w); }
    }
    char what[96]; snprintf(what, sizeof what, "%s: %ld pairs", fn, n);
    CHECK(bad == 0, what);
}
static uint64_t r_add(uint64_t a, uint64_t b) { return a + b; }
static uint64_t r_sub(uint64_t a, uint64_t b) { return a - b; }
static uint64_t r_mul(uint64_t a, uint64_t b) { return a * b; }
static uint64_t r_divu(uint64_t a, uint64_t b) { return b ? a / b : 0; }
static uint64_t r_remu(uint64_t a, uint64_t b) { return b ? a % b : 0; }
static uint64_t r_and(uint64_t a, uint64_t b) { return a & b; }
static uint64_t r_or(uint64_t a, uint64_t b) { return a | b; }
static uint64_t r_xor(uint64_t a, uint64_t b) { return a ^ b; }
static uint64_t r_eq(uint64_t a, uint64_t b) { return a == b; }
static uint64_t r_ne(uint64_t a, uint64_t b) { return a != b; }
static uint64_t r_lts(uint64_t a, uint64_t b) { return (int64_t)a < (int64_t)b; }
static uint64_t r_ltu(uint64_t a, uint64_t b) { return a < b; }
static uint64_t r_les(uint64_t a, uint64_t b) { return (int64_t)a <= (int64_t)b; }
static uint64_t r_leu(uint64_t a, uint64_t b) { return a <= b; }
static uint64_t r_gts(uint64_t a, uint64_t b) { return (int64_t)a > (int64_t)b; }
static uint64_t r_gtu(uint64_t a, uint64_t b) { return a > b; }
static uint64_t r_ges(uint64_t a, uint64_t b) { return (int64_t)a >= (int64_t)b; }
static uint64_t r_geu(uint64_t a, uint64_t b) { return a >= b; }
static uint64_t r_mulu32(uint64_t a, uint64_t b) { return (uint64_t)(uint32_t)a * (uint32_t)b; }
static uint64_t r_muls32(uint64_t a, uint64_t b) { return (uint64_t)((int64_t)(int32_t)a * (int32_t)b); }

/* the unary ones on a value, all at once */
static int unary_bad;
static void un(uint64_t a) {
    struct { const char* fn; uint64_t got, want; } t[] = {
        { "i64_neg", c1("i64_neg", a), 0 - a },
        { "i64_not", c1("i64_not", a), ~a },
        { "i64_eqz", (uint32_t)p1("i64_eqz", a), a == 0 },
        { "i64_clz", (uint32_t)p1("i64_clz", a), (uint64_t)clz64(a) },
        { "i64_ctz", (uint32_t)p1("i64_ctz", a), (uint64_t)ctz64(a) },
        { "i64_popcnt", (uint32_t)p1("i64_popcnt", a), (uint64_t)pop64(a) },
        { "i64_to_s32", (uint32_t)p1("i64_to_s32", a), (uint32_t)a },
        { "i64_fits_s32", (uint32_t)p1("i64_fits_s32", a), (int64_t)a == (int64_t)(int32_t)a },
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++)
        if (t[i].got != t[i].want) { unary_bad++; show(t[i].fn, a, 0, t[i].got, t[i].want); }
    int32_t x = (int32_t)a;
    if (both(call("i64_from_s32", &x, 1)) != (uint64_t)(int64_t)x) { unary_bad++; show("i64_from_s32", a, 0, 0, 0); }
    if (both(call("i64_from_u32", &x, 1)) != (uint64_t)(uint32_t)x) { unary_bad++; show("i64_from_u32", a, 0, 0, 0); }
}
static int shift_bad;
static void shifts(uint64_t a, int32_t c) {
    int k = c & 63;
    uint64_t w1 = a << k, w2 = (uint64_t)((int64_t)a >> k), w3 = a >> k;
    uint64_t g1 = sh("i64_shl", a, c), g2 = sh("i64_shr_s", a, c), g3 = sh("i64_shr_u", a, c);
    if (g1 != w1) { shift_bad++; show("i64_shl", a, (uint64_t)c, g1, w1); }
    if (g2 != w2) { shift_bad++; show("i64_shr_s", a, (uint64_t)c, g2, w2); }
    if (g3 != w3) { shift_bad++; show("i64_shr_u", a, (uint64_t)c, g3, w3); }
    uint64_t w4 = k ? (a << k) | (a >> (64 - k)) : a, w5 = k ? (a >> k) | (a << (64 - k)) : a;
    uint64_t g4 = sh("i64_rotl", a, c), g5 = sh("i64_rotr", a, c);
    if (g4 != w4) { shift_bad++; show("i64_rotl", a, (uint64_t)c, g4, w4); }
    if (g5 != w5) { shift_bad++; show("i64_rotr", a, (uint64_t)c, g5, w5); }
}

/* text */
static uint32_t OUT, IN;
static int str_of(uint64_t a, int sgn, int cap, char* got) {
    int32_t v[5] = { (int32_t)lo(a), (int32_t)hi(a), sgn, (int32_t)OUT, cap };
    int n = call("i64_str", v, 5);
    size_t g = 0; nb_program_mem_read(P, OUT, (uint8_t*)got, 40, &g); got[39] = 0;
    return n;
}
static uint64_t parse(const char* s, int n, int* err) {
    nb_program_mem_write(P, IN, (const uint8_t*)s, strlen(s) + 1);
    int32_t v[2] = { (int32_t)IN, n < 0 ? (int32_t)strlen(s) : n };
    uint64_t r = both(call("i64_parse", v, 2));
    *err = call("i64_err", 0, 0);
    return r;
}
static int text_bad;
static void text(uint64_t a) {
    char want[40], got[40]; int err;
    for (int sgn = 0; sgn < 2; sgn++) {
        if (sgn) snprintf(want, sizeof want, "%" PRId64, (int64_t)a); else snprintf(want, sizeof want, "%" PRIu64, a);
        int n = str_of(a, sgn, 40, got);
        if (n != (int)strlen(want) || strcmp(got, want)) { text_bad++; if (bad_shown++ < 12) printf("    i64_str %s: got \"%s\" (%d)\n", want, got, n); }
        uint64_t back = parse(want, -1, &err);
        if (back != a || err) { text_bad++; if (bad_shown++ < 12) printf("    i64_parse \"%s\": 0x%016" PRIx64 " err %d\n", want, back, err); }
    }
}

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    FILE* f = fopen(argv[1], "rb"); if (!f) { printf("no %s\n", argv[1]); return 1; }
    static char src[1 << 20]; size_t n = fread(src, 1, sizeof src - 1, f); src[n] = 0; fclose(f);
    nb_module* m = nb_parse(src, argv[1]); nb_bytecode* bc = nb_emit_bytecode(m, 1);
    if (!bc) { printf("emit failed\n"); return 1; }
    P = nb_program_link(bc, 0, 0);
    if (!P) { printf("link failed\n"); return 1; }
    const nb_meta* meta = nb_module_meta(m); if (meta && meta->memory > 0) nb_program_set_initial_pages(P, meta->memory);
    OUT = 8192; IN = 4096;
    printf("i64: 64-bit numbers as two halves\n");

    edge(0); edge(1); edge(2); edge(3); edge(7); edge(10);
    edge((uint64_t)-1); edge((uint64_t)-2); edge((uint64_t)INT64_MIN); edge((uint64_t)INT64_MAX);
    edge((uint64_t)INT64_MIN + 1); edge((uint64_t)INT64_MAX - 1);
    edge(0x7FFFFFFF); edge(0x80000000); edge(0xFFFFFFFF); edge(0x100000000ull); edge(0x100000001ull);
    edge(0xFFFF); edge(0x10000); edge(0x10001); edge(0xFFFFFFFF00000000ull); edge(0x00000000FFFFFFFFull);
    edge(0x8000000080000000ull); edge(0x7FFFFFFF7FFFFFFFull); edge(0xFFFFFFFF7FFFFFFFull); edge(0x80000000FFFFFFFFull);
    for (int k = 0; k < 64; k++) {
        uint64_t p = (uint64_t)1 << k;
        edge(p); edge(p - 1); edge(p + 1); edge(0 - p);
    }
    { uint64_t t = 1; for (int k = 0; k < 20; k++) { t *= 10; edge(t); edge(t - 1); edge(0 - t); } }
    printf("  %d edge values (%d pairs), then 100000 random pairs each\n", nedge, nedge * nedge);

    bin("i64_add", r_add, 0);   bin("i64_sub", r_sub, 0);   bin("i64_mul", r_mul, 0);
    bin("i64_div_u", r_divu, 0); bin("i64_rem_u", r_remu, 0);
    bin("i64_div_s", div_s, 0); bin("i64_rem_s", rem_s, 0);
    bin("i64_and", r_and, 0);   bin("i64_or", r_or, 0);     bin("i64_xor", r_xor, 0);
    bin("i64_eq", r_eq, 1);     bin("i64_ne", r_ne, 1);
    bin("i64_lt_s", r_lts, 1);  bin("i64_lt_u", r_ltu, 1);  bin("i64_le_s", r_les, 1); bin("i64_le_u", r_leu, 1);
    bin("i64_gt_s", r_gts, 1);  bin("i64_gt_u", r_gtu, 1);  bin("i64_ge_s", r_ges, 1); bin("i64_ge_u", r_geu, 1);
    /* the 32 x 32 products take the low halves as their two numbers */
    {
        int bad = 0; long cnt = 0;
        for (int pass = 0; pass < 2; pass++) {
            const char* fn = pass ? "i64_mul_s32" : "i64_mul_u32";
            ref2 rf = pass ? r_muls32 : r_mulu32;
            for (int i = 0; i < nedge; i++)
                for (int j = 0; j < nedge; j++) {
                    int32_t v[2] = { (int32_t)lo(edges[i]), (int32_t)lo(edges[j]) };
                    uint64_t g = both(call(fn, v, 2)), w = rf(edges[i], edges[j]); cnt++;
                    if (g != w) { bad++; show(fn, edges[i], edges[j], g, w); }
                }
            for (int i = 0; i < 100000; i++) {
                uint64_t a = mixed(), b = mixed();
                int32_t v[2] = { (int32_t)lo(a), (int32_t)lo(b) };
                uint64_t g = both(call(fn, v, 2)), w = rf(a, b); cnt++;
                if (g != w) { bad++; show(fn, a, b, g, w); }
            }
        }
        char what[96]; snprintf(what, sizeof what, "i64_mul_u32, i64_mul_s32: %ld pairs", cnt);
        CHECK(bad == 0, what);
    }
    for (int i = 0; i < nedge; i++) un(edges[i]);
    for (int i = 0; i < 100000; i++) un(mixed());
    CHECK(unary_bad == 0, "neg not eqz clz ctz popcnt to_s32 fits_s32 from_s32 from_u32");
    for (int i = 0; i < nedge; i++) for (int c = 0; c <= 70; c++) shifts(edges[i], c);
    for (int i = 0; i < nedge; i++) { shifts(edges[i], -1); shifts(edges[i], 127); shifts(edges[i], 128); shifts(edges[i], INT32_MIN); }
    for (int i = 0; i < 100000; i++) shifts(mixed(), (int32_t)(rnd() % 4 ? rnd() % 80 : rnd()));
    CHECK(shift_bad == 0, "shl shr_s shr_u rotl rotr: every count 0..70, past 64, random");

    /* division by zero and the one signed overflow */
    {
        int e1, e2, e3;
        uint64_t q = c2("i64_div_u", 12345, 0); e1 = call("i64_err", 0, 0);
        uint64_t r = c2("i64_rem_s", (uint64_t)-5, 0); e2 = call("i64_err", 0, 0);
        uint64_t q2 = c2("i64_div_s", 12345, 5); e3 = call("i64_err", 0, 0);
        CHECK(q == 0 && r == 0 && e1 == 1 && e2 == 1 && q2 == 2469 && e3 == 0, "by 0: result 0 and i64_err 1; the next division clears it");
        CHECK(c2("i64_div_s", (uint64_t)INT64_MIN, (uint64_t)-1) == (uint64_t)INT64_MIN
              && c2("i64_rem_s", (uint64_t)INT64_MIN, (uint64_t)-1) == 0, "MIN / -1 wraps to MIN, MIN rem -1 is 0");
        CHECK(c2("i64_div_s", (uint64_t)-7, 2) == (uint64_t)-3 && c2("i64_rem_s", (uint64_t)-7, 2) == (uint64_t)-1
              && c2("i64_rem_s", 7, (uint64_t)-2) == 1, "signed: toward zero, the remainder takes a's sign");
    }

    /* text */
    for (int i = 0; i < nedge; i++) text(edges[i]);
    for (int i = 0; i < 100000; i++) text(mixed());
    CHECK(text_bad == 0, "i64_str (signed, unsigned) and i64_parse back");
    {
        char got[40]; int err;
        CHECK(str_of((uint64_t)INT64_MIN, 1, 21, got) == 20 && !strcmp(got, "-9223372036854775808")
              && str_of((uint64_t)INT64_MIN, 1, 20, got) == -1 && got[0] == 0
              && str_of(0, 0, 2, got) == 1 && !strcmp(got, "0"), "i64_str: exactly room for the 0 byte, -1 without it");
        uint64_t v;
        v = parse("18446744073709551615", -1, &err); int ok1 = v == UINT64_MAX && !err;
        v = parse("18446744073709551616", -1, &err); int ok2 = v == 0 && err;
        v = parse("-9223372036854775808", -1, &err); int ok3 = v == (uint64_t)INT64_MIN && !err;
        v = parse("-9223372036854775809", -1, &err); int ok4 = v == 0 && err;
        v = parse("99999999999999999999", -1, &err); int ok5 = err;
        v = parse("+42", -1, &err); int ok6 = v == 42 && !err;
        v = parse("-0", -1, &err); int ok7 = v == 0 && !err;
        CHECK(ok1 && ok2 && ok3 && ok4 && ok5 && ok6 && ok7, "i64_parse: the ends of both ranges, one past each refused");
        int bad = 0;
        const char* no[] = { "", "-", "+", "12a", " 1", "1 ", "--1", "0x10", "1.5" };
        for (unsigned i = 0; i < sizeof no / sizeof no[0]; i++) { parse(no[i], -1, &err); if (!err) { bad++; printf("    \"%s\" taken\n", no[i]); } }
        v = parse("12345", 3, &err); int ok8 = v == 123 && !err;
        nb_program_mem_write(P, IN, (const uint8_t*)"77\0" "99", 5);
        int32_t a2[2] = { (int32_t)IN, 5 }; v = both(call("i64_parse", a2, 2)); int ok9 = v == 77 && !call("i64_err", 0, 0);
        CHECK(bad == 0 && ok8 && ok9, "i64_parse: bad text refused; ends at n bytes or a 0 byte");
    }

    /* instruction counts a call (in the interpreter, the call itself and
     * i64_hi not counted) */
    {
        struct { const char* fn; uint64_t a, b; const char* what; } t[] = {
            { "i64_add", 0xFFFFFFFFull, 1, "" },
            { "i64_sub", 5, 7, "" },
            { "i64_lt_s", 5, 7, "" },
            { "i64_mul", 0x123456789ABCDEF0ull, 0x0FEDCBA987654321ull, "" },
            { "i64_div_u", 1000000, 7, "both 32-bit" },
            { "i64_div_u", 0x123456789ABCDEF0ull, 1000, "by under 2^16" },
            { "i64_div_u", 0x123456789ABCDEF0ull, 1000000007, "by a 32-bit number" },
            { "i64_div_u", 0x123456789ABCDEF0ull, 0x100000001ull, "by 64-bit, 28-bit quotient" },
            { "i64_div_u", 0xFFFFFFFFFFFFFFFFull, 0x1FFFFFFFFull, "by 64-bit, 32-bit quotient" },
            { "i64_div_u", 0x123456789ABCDEF0ull, 0x123456789ABCDEF0ull, "by 64-bit, quotient 1" },
            { "i64_div_s", (uint64_t)-1000000000000ll, 12345, "signed, by 32-bit" },
        };
        for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
            c2(t[i].fn, t[i].a, t[i].b);
            printf("  %-10s %-28s %5lld instructions\n", t[i].fn, t[i].what, insns);
        }
        char got[40]; str_of((uint64_t)INT64_MIN, 1, 40, got);
        printf("  %-10s %-28s %5lld instructions\n", "i64_str", "-9223372036854775808", insns);
    }

    printf(fails ? "i64: %d FAILED\n" : "i64: all passed\n", fails);
    return fails ? 1 : 0;
}
