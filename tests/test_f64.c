/* test_f64.c: f64.nb (doubles in software on pairs of 32-bit halves)
 * through the real parser, bytecode and interpreter, each function
 * called directly. Every result is compared bit for bit with the C
 * library's double (NaN results only as NaN: f64.nb always gives the
 * default quiet NaN). Inputs: a list of special values (zeros,
 * infinities, NaN, subnormals, the normal limits, 1, 0.1, 1/3, powers
 * of two, values near 2^31, 2^32, 2^53, 2^63, 2^64), every pair of them,
 * then N random cases per function (default 100000; `f64test f64.nb N`)
 * from a fixed-seed generator mixing random bit patterns, normal
 * numbers of near and of far apart exponents, and integers. Also:
 * conversions, floor/ceil/trunc/round, f64_str / f64_parse round trips,
 * and the number of NB instructions the common cases take.
 *
 * Built with -DF64_NATIVE (make check-native, on an AArch64 core under
 * QEMU) the module runs as native code, and its text results are
 * compared with the same module interpreted instead of with the C
 * library: picolibc's strtod and printf there are not exact for long
 * inputs (the host's glibc is, and the host run checks against it). */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <math.h>
#include <float.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"
#ifdef F64_NATIVE
#include "nb_native.h"
static nb_program* PI;      /* the module interpreted: the oracle for text */
#endif

static nb_program* P;
static int fails, checks;
static long long insn_sum[32];
static long insn_n[32];

static uint64_t bits(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
static double dbl(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }
static uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float flt(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

static nb_interp_result last;
static int last_insn;
static int32_t call(const char* fn, int32_t* args, int n) {
    nb_interp_opts o = { 0 }; o.instructions_max = 100000000;
    last = nb_interp_call(P, fn, args, n, &o);
    if (last.trapped) { printf("  trap in %s: %s\n", fn, o.trap_msg); fails++; }
    return last.value;
}
static uint32_t hi_now(void) { return (uint32_t)call("f64_hi", 0, 0); }
/* a double result: low word returned, high from f64_hi */
static uint64_t callD(const char* fn, int32_t* args, int n, int slot) {
    uint32_t lo = (uint32_t)call(fn, args, n);
    last_insn = last.insn_count;
    if (slot >= 0) { insn_sum[slot] += last.insn_count; insn_n[slot]++; }
    return (uint64_t)hi_now() << 32 | lo;
}
static uint64_t op2(const char* fn, double a, double b, int slot) {
    uint64_t x = bits(a), y = bits(b);
    int32_t args[4] = { (int32_t)x, (int32_t)(x >> 32), (int32_t)y, (int32_t)(y >> 32) };
    return callD(fn, args, 4, slot);
}
static uint64_t op1(const char* fn, double a, int slot) {
    uint64_t x = bits(a);
    int32_t args[2] = { (int32_t)x, (int32_t)(x >> 32) };
    return callD(fn, args, 2, slot);
}
static int32_t test1(const char* fn, double a) {
    uint64_t x = bits(a);
    int32_t args[2] = { (int32_t)x, (int32_t)(x >> 32) };
    return call(fn, args, 2);
}
static int32_t test2(const char* fn, double a, double b) {
    uint64_t x = bits(a), y = bits(b);
    int32_t args[4] = { (int32_t)x, (int32_t)(x >> 32), (int32_t)y, (int32_t)(y >> 32) };
    return call(fn, args, 4);
}
static int same(uint64_t got, double want) {
    if (isnan(want)) return isnan(dbl(got));
    return got == bits(want);
}
static int shown;
static void bad(const char* fn, double a, double b, uint64_t got, double want) {
    fails++;
    if (shown++ < 30)
        printf("  %s(%.17g [%016llx], %.17g [%016llx]) = %016llx, want %016llx (%.17g)\n", fn,
               a, (unsigned long long)bits(a), b, (unsigned long long)bits(b),
               (unsigned long long)got, (unsigned long long)bits(want), want);
}

/* ─── inputs ─── */
static uint64_t rs = 0x9E3779B97F4A7C15ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static double rnd_normal(int emin, int emax) {
    int e = emin + (int)(rnd() % (uint64_t)(emax - emin + 1));
    uint64_t u = (rnd() & 0x000FFFFFFFFFFFFFull) | (uint64_t)(e + 1023) << 52;
    if (rnd() & 1) u |= 1ull << 63;
    return dbl(u);
}
/* a random input: kind chosen by r */
static double rnd_any(int k) {
    switch (k % 8) {
    case 0: return dbl(rnd());                                   /* any bit pattern */
    case 1: return rnd_normal(-30, 30);
    case 2: return rnd_normal(-1022, 1023);
    case 3: { int64_t i = (int64_t)(rnd() >> (rnd() % 64)); return (double)((rnd() & 1) ? -i : i); }
    case 4: return dbl(rnd() & 0x800FFFFFFFFFFFFFull);           /* subnormal */
    case 5: return rnd_normal(-1022, -1000);
    case 6: return rnd_normal(990, 1023);
    default: return (double)(int32_t)rnd();
    }
}
/* b near a: the same exponent or a few apart (cancellation, alignment) */
static double rnd_near(double a) {
    uint64_t u = bits(a);
    int k = (int)(rnd() % 6);
    if (k == 0) return dbl(u ^ (rnd() & 0xFFull));                       /* last bits differ */
    if (k == 1) return dbl((u ^ (1ull << 63)) ^ (rnd() & 0xFFFFFFull));  /* opposite sign, near */
    if (k == 2) return dbl(u + (rnd() % 64) * (1ull << 52) - 32 * (1ull << 52));
    if (k == 3) return -a;
    if (k == 4) return dbl(u + (uint64_t)((int64_t)(rnd() % 1000) - 500));
    return dbl((u & 0xFFF0000000000000ull) | (rnd() & 0x000FFFFFFFFFFFFFull));
}

static double specials[256];
static int nspec;
static void spec_init(void) {
    double s[] = {
        0.0, 1.0, 0.1, 1.0 / 3, 2.0, 0.5, 3.0, 10.0, 1e10, 1e-10, 1e300, 1e-300, 123.456,
        INFINITY, NAN, DBL_MAX, DBL_MIN, DBL_TRUE_MIN, dbl(0x000FFFFFFFFFFFFFull), dbl(0x0010000000000001ull),
        2147483647.0, 2147483648.0, 2147483647.5, 2147483648.5, 4294967295.0, 4294967296.0, 4294967296.5,
        9007199254740992.0, 9007199254740993.0, 9007199254740991.0, 9007199254740994.0,
        9223372036854775807.0, 9223372036854774784.0, 18446744073709551615.0, 18446744073709549568.0,
        0.5000000000000001, 0.49999999999999994, 1.5, 2.5, 1e21, 1e22, 1e23, 4503599627370496.5,
        4503599627370497.0, 1.7976931348623157e308 / 2, 6.103515625e-05, 65504.0,
        3.4028234663852886e38, 3.4028235677973366e38, 1.1754943508222875e-38, 1.401298464324817e-45,
        7.006492321624085e-46, 1.0000000596046448,
    };
    nspec = 0;
    for (size_t i = 0; i < sizeof s / sizeof s[0]; i++) { specials[nspec++] = s[i]; specials[nspec++] = -s[i]; }
}

static double c_min(double a, double b) {
    if (isnan(a) || isnan(b)) return NAN;
    if (a == 0 && b == 0) return signbit(a) ? a : b;
    return a < b ? a : b;
}
static double c_max(double a, double b) {
    if (isnan(a) || isnan(b)) return NAN;
    if (a == 0 && b == 0) return signbit(a) ? b : a;
    return a > b ? a : b;
}
static double js_round(double x) {
    if (isnan(x) || isinf(x) || x == 0) return x;
    if (x > 0 && x < 0.5) return 0.0;
    if (x < 0 && x >= -0.5) return -0.0;
    double f = floor(x);
    return (x - f >= 0.5) ? f + 1 : f;
}

/* the arithmetic: a, b against C */
static void arith(double a, double b) {
    uint64_t g;
    g = op2("f64_add", a, b, 0); if (!same(g, a + b)) bad("add", a, b, g, a + b);
    g = op2("f64_sub", a, b, 1); if (!same(g, a - b)) bad("sub", a, b, g, a - b);
    g = op2("f64_mul", a, b, 2); if (!same(g, a * b)) bad("mul", a, b, g, a * b);
    g = op2("f64_div", a, b, 3); if (!same(g, a / b)) bad("div", a, b, g, a / b);
    checks += 4;
}
static void arith_more(double a, double b) {
    uint64_t g;
    g = op2("f64_rem", a, b, 5); if (!same(g, fmod(a, b))) bad("rem", a, b, g, fmod(a, b));
    g = op2("f64_min", a, b, -1); if (!same(g, c_min(a, b))) bad("min", a, b, g, c_min(a, b));
    g = op2("f64_max", a, b, -1); if (!same(g, c_max(a, b))) bad("max", a, b, g, c_max(a, b));
    int r;
    r = test2("f64_eq", a, b); if (r != (a == b)) bad("eq", a, b, r, a == b);
    r = test2("f64_lt", a, b); if (r != (a < b)) bad("lt", a, b, r, a < b);
    r = test2("f64_le", a, b); if (r != (a <= b)) bad("le", a, b, r, a <= b);
    r = test2("f64_gt", a, b); if (r != (a > b)) bad("gt", a, b, r, a > b);
    r = test2("f64_ge", a, b); if (r != (a >= b)) bad("ge", a, b, r, a >= b);
    checks += 8;
}
static void one(double a) {
    uint64_t g;
    g = op1("f64_sqrt", a, 4); if (!same(g, sqrt(a))) bad("sqrt", a, 0, g, sqrt(a));
    g = op1("f64_neg", a, -1); if (g != bits(-a) && !(isnan(a) && isnan(dbl(g)))) bad("neg", a, 0, g, -a);
    g = op1("f64_abs", a, -1); if (g != bits(fabs(a)) && !(isnan(a) && isnan(dbl(g)))) bad("abs", a, 0, g, fabs(a));
    checks += 3;
}

/* ─── conversions ─── */
static void bad_i(const char* fn, double a, long long got, long long want) {
    fails++;
    if (shown++ < 30)
        printf("  %s(%.17g [%016llx]) = %lld, want %lld\n", fn, a, (unsigned long long)bits(a), got, want);
}
static void bad_u(const char* fn, uint64_t a, uint64_t got, double want) {
    fails++;
    if (shown++ < 30)
        printf("  %s(%016llx) = %016llx, want %016llx (%.17g)\n", fn, (unsigned long long)a,
               (unsigned long long)got, (unsigned long long)bits(want), want);
}
static int32_t want_s32(double x) {
    if (isnan(x)) return 0;
    if (x >= 2147483648.0) return INT32_MAX;
    if (x <= -2147483649.0) return INT32_MIN;
    return (int32_t)x;
}
static int64_t want_i64(double x) {
    if (isnan(x)) return 0;
    if (x >= 9223372036854775808.0) return INT64_MAX;
    if (x < -9223372036854775808.0) return INT64_MIN;
    return (int64_t)x;
}
static uint32_t want_u32(double x) {
    if (isnan(x) || x <= -1.0) return 0;
    if (x >= 4294967296.0) return UINT32_MAX;
    return (uint32_t)x;
}
static uint64_t want_u64(double x) {
    if (isnan(x) || x <= -1.0) return 0;
    if (x >= 18446744073709551616.0) return UINT64_MAX;
    return (uint64_t)x;
}
static int32_t want_toint32(double x) {
    if (!isfinite(x)) return 0;
    double t = fmod(trunc(x), 4294967296.0);       /* exact */
    return (int32_t)(uint32_t)(int64_t)t;
}
static void from_ints(uint32_t x) {
    int32_t a = (int32_t)x; uint64_t g;
    g = callD("f64_from_s32", &a, 1, -1); if (!same(g, (double)a)) bad_u("from_s32", x, g, (double)a);
    g = callD("f64_from_u32", &a, 1, -1); if (!same(g, (double)x)) bad_u("from_u32", x, g, (double)x);
    checks += 2;
}
static void from_64(uint64_t x) {
    int32_t a[2] = { (int32_t)x, (int32_t)(x >> 32) }; uint64_t g;
    g = callD("f64_from_i64", a, 2, -1); if (!same(g, (double)(int64_t)x)) bad_u("from_i64", x, g, (double)(int64_t)x);
    g = callD("f64_from_u64", a, 2, -1); if (!same(g, (double)x)) bad_u("from_u64", x, g, (double)x);
    checks += 2;
}
static void to_ints(double x) {
    int32_t r = test1("f64_to_s32_trunc", x); if (r != want_s32(x)) bad_i("to_s32_trunc", x, r, want_s32(x));
    uint64_t g = op1("f64_to_i64_trunc", x, -1); if ((int64_t)g != want_i64(x)) bad_i("to_i64_trunc", x, (int64_t)g, want_i64(x));
    r = test1("f64_toint32", x); if (r != want_toint32(x)) bad_i("toint32", x, r, want_toint32(x));
    /* to an f32: the C cast rounds to nearest even */
    uint32_t fb = (uint32_t)test1("f64_to_f32bits", x); float wf = (float)x;
    if (!(fb == fbits(wf) || (isnan(wf) && isnan(flt(fb))))) bad_i("to_f32bits", x, fb, fbits(wf));
    g = op1("f64_floor", x, -1); if (!same(g, floor(x))) bad("floor", x, 0, g, floor(x));
    g = op1("f64_ceil", x, -1); if (!same(g, ceil(x))) bad("ceil", x, 0, g, ceil(x));
    g = op1("f64_trunc", x, -1); if (!same(g, trunc(x))) bad("trunc", x, 0, g, trunc(x));
    g = op1("f64_round", x, -1); if (!same(g, js_round(x))) bad("round", x, 0, g, js_round(x));
    g = op1("f64_round_away", x, -1); if (!same(g, round(x))) bad("round_away", x, 0, g, round(x));
    g = op1("f64_nearest", x, -1); if (!same(g, nearbyint(x))) bad("nearest", x, 0, g, nearbyint(x));
    r = test1("f64_to_u32_trunc", x); if ((uint32_t)r != want_u32(x)) bad_i("to_u32_trunc", x, (uint32_t)r, want_u32(x));
    g = op1("f64_to_u64_trunc", x, -1); if (g != want_u64(x)) bad_i("to_u64_trunc", x, (long long)g, (long long)want_u64(x));
    int t = test1("f64_isnan", x) != !!isnan(x) || test1("f64_isinf", x) != !!isinf(x) || test1("f64_isfinite", x) != !!isfinite(x);
    if (t) bad_i("isnan/isinf/isfinite", x, 0, 1);
    checks += 15;
}
static void from_f32(uint32_t b) {
    int32_t a = (int32_t)b;
    uint64_t g = callD("f64_from_f32bits", &a, 1, -1);
    if (!same(g, (double)flt(b))) bad_u("from_f32bits", b, g, (double)flt(b));
    checks++;
}
static void conversions(long N) {
    printf("f64: conversions and rounding, specials and %ld random cases each\n", N);
    uint32_t i32s[] = { 0, 1, 2, 3, 0x7FFFFFFF, 0x80000000, 0x80000001, 0xFFFFFFFF, 0xFFFFFFFE, 1000000, 0x00FFFFFF, 0x01000001 };
    for (size_t i = 0; i < sizeof i32s / sizeof i32s[0]; i++) from_ints(i32s[i]);
    uint64_t i64s[] = { 0, 1, 0x7FFFFFFFFFFFFFFFull, 0x8000000000000000ull, 0xFFFFFFFFFFFFFFFFull, 0x001FFFFFFFFFFFFFull,
                        0x0020000000000001ull, 0x0020000000000003ull, 0x8000000000000400ull, 0x8000000000000401ull,
                        0x8000000000000C00ull, 0xFFFFFFFFFFFFFC00ull, 0x7FFFFFFFFFFFFE00ull, 1ull << 53, (1ull << 53) + 1 };
    for (size_t i = 0; i < sizeof i64s / sizeof i64s[0]; i++) from_64(i64s[i]);
    for (int i = 0; i < nspec; i++) {
        to_ints(specials[i]);
        to_ints(nextafter(specials[i], INFINITY)); to_ints(nextafter(specials[i], -INFINITY));
        to_ints(specials[i] + 0.5); to_ints(specials[i] - 0.5);
    }
    uint32_t f32s[] = { 0, 0x80000000, 1, 0x80000001, 0x007FFFFF, 0x00800000, 0x7F7FFFFF, 0x7F800000, 0xFF800000,
                        0x7FC00000, 0x7F800001, 0x3F800000, 0x3DCCCCCD };
    for (size_t i = 0; i < sizeof f32s / sizeof f32s[0]; i++) from_f32(f32s[i]);
    for (long i = 0; i < N; i++) {
        uint32_t r = (uint32_t)rnd();
        from_ints(r); from_ints(r >> (rnd() % 32));
        uint64_t q = rnd(); from_64(q); from_64(q >> (rnd() % 64));
        from_f32(r);
        double x = rnd_any((int)(rnd() % 8));
        to_ints(x);
        /* halves and near-halves for round; values in the f32 range */
        to_ints((double)(int32_t)rnd() / 2); to_ints((double)(int32_t)rnd() / 4 + 0.25 * (rnd() & 1));
        to_ints(ldexp((double)(rnd() >> 11), (int)(rnd() % 300) - 200));
    }
    printf("  %d checks, %d failed\n", checks, fails);
}

/* ─── text ─── */
/* the module's memory where the kernel puts a caller's strings */
static uint32_t top_area(void) { return (uint32_t)nb_program_mem_size(P) - 16384; }
static long str_insn, str_n, str_max;
static const char* nb_str(double x, char* buf) {
    uint64_t u = bits(x); uint32_t at = top_area();
    int32_t args[4] = { (int32_t)u, (int32_t)(u >> 32), (int32_t)at, 64 };
    int n = call("f64_str", args, 4);
    str_insn += last.insn_count; str_n++; if (last.insn_count > str_max) str_max = last.insn_count;
    size_t got = 0;
    if (n < 0 || n > 63) n = 0;
    nb_program_mem_read(P, at, (uint8_t*)buf, (size_t)n, &got); buf[n] = 0;
    return buf;
}
static long parse_insn, parse_n, parse_max;
static uint64_t nb_parse_text(const char* s) {
    uint32_t at = top_area(); size_t n = strlen(s);
    if (n > 15000) n = 15000;
    nb_program_mem_write(P, at, (const uint8_t*)s, n);
    int32_t args[2] = { (int32_t)at, (int32_t)n };
    uint64_t r = callD("f64_parse", args, 2, -1);
    parse_insn += last_insn; parse_n++; if (last_insn > parse_max) parse_max = last_insn;
    return r;
}
/* what f64_str should write: the fewest correctly rounded digits (1,
 * 2, ... 17) that read back (C's printf and strtod are exact), in
 * JavaScript's Number::toString form */
static void want_str(double x, char* out) {
    if (isnan(x)) { strcpy(out, "NaN"); return; }
    char* o = out;
    if (signbit(x)) *o++ = '-';
    x = fabs(x);
    if (isinf(x)) { strcpy(o, "Infinity"); return; }
    if (x == 0) { strcpy(o, "0"); return; }
    char buf[64], dig[32]; int k = 0, e10 = 0;
    for (int p = 1; p <= 17; p++) {
        snprintf(buf, sizeof buf, "%.*e", p - 1, x);
        if (strtod(buf, 0) == x || p == 17) break;
        /* the nearest p digits do not read back: the next p-digit
         * number above or below may (beside a power of two) */
        unsigned long long d = 0; int e = atoi(strchr(buf, 'e') + 1), found = 0;
        for (char* c = buf; *c != 'e'; c++) if (*c >= '0' && *c <= '9') d = d * 10 + (unsigned long long)(*c - '0');
        for (int s = -1; s <= 1 && !found; s += 2) {
            char t[40], nb[64]; unsigned long long v = d + (unsigned long long)s; int ee = e;
            snprintf(t, sizeof t, "%llu", v);
            if ((int)strlen(t) > p) ee++;
            if ((int)strlen(t) < p) { ee--; strcat(t, "9"); }
            snprintf(nb, sizeof nb, "%c.%se%d", t[0], t + 1, ee);
            if (strtod(nb, 0) == x) { strcpy(buf, nb); found = 1; }
        }
        if (found) break;
    }
    for (char* c = buf; *c && *c != 'e'; c++) if (*c >= '0' && *c <= '9') dig[k++] = *c;
    e10 = atoi(strchr(buf, 'e') + 1);
    while (k > 1 && dig[k - 1] == '0') k--;
    dig[k] = 0;
    int n = e10 + 1;                       /* the point after n digits */
    if (k <= n && n <= 21) { o += sprintf(o, "%s", dig); for (int i = 0; i < n - k; i++) *o++ = '0'; *o = 0; }
    else if (n > 0 && n <= 21) sprintf(o, "%.*s.%s", n, dig, dig + n);
    else if (n > -6 && n <= 0) { o += sprintf(o, "0."); for (int i = 0; i < -n; i++) *o++ = '0'; sprintf(o, "%s", dig); }
    else if (k == 1) sprintf(o, "%se%c%d", dig, n - 1 < 0 ? '-' : '+', abs(n - 1));
    else sprintf(o, "%c.%se%c%d", dig[0], dig + 1, n - 1 < 0 ? '-' : '+', abs(n - 1));
}
static void str_one(double x) {
    char got[80], want[80];
    nb_str(x, got);
#ifdef F64_NATIVE
    { nb_program* n = P; P = PI; nb_str(x, want); P = n; }
#else
    want_str(x, want);
#endif
    checks += 2;
    if (strcmp(got, want)) { fails++; if (shown++ < 30) printf("  str(%.17g [%016llx]) = \"%s\", want \"%s\"\n", x, (unsigned long long)bits(x), got, want); }
    uint64_t back = bits(strtod(got, 0));
    if (!isnan(x) && back != bits(x) && !(x == 0 && back == bits(x))) {
        fails++; if (shown++ < 30) printf("  str(%.17g) = \"%s\" reads back as %016llx\n", x, got, (unsigned long long)back);
    }
}
static void parse_one(const char* s) {
    uint64_t g = nb_parse_text(s);
#ifdef F64_NATIVE
    double want; { nb_program* n = P; P = PI; want = dbl(nb_parse_text(s)); P = n; }
#else
    double want = strtod(s, 0);
#endif
    checks++;
    if (!same(g, want)) {
        fails++;
        if (shown++ < 30) printf("  parse(\"%.80s\"%s) = %016llx, want %016llx (%.17g)\n", s, strlen(s) > 80 ? "..." : "",
                                 (unsigned long long)g, (unsigned long long)bits(want), want);
    }
}
static void parse_is(const char* s, double want) {
    uint64_t g = nb_parse_text(s);
    checks++;
    if (!same(g, want)) { fails++; if (shown++ < 30) printf("  parse(\"%s\") = %016llx (%.17g), want %.17g\n", s, (unsigned long long)g, dbl(g), want); }
}
static void str_is(double x, const char* want) {
    char got[80]; nb_str(x, got); checks++;
    if (strcmp(got, want)) { fails++; if (shown++ < 30) printf("  str(%.17g) = \"%s\", want \"%s\"\n", x, got, want); }
}
static void text(long N) {
    long sN = N / 50;
    printf("f64: text, listed values, every power of two, 600 exact halfway texts and %ld random doubles\n", sN);
    str_is(0.1, "0.1"); str_is(-0.0, "-0"); str_is(0.0, "0"); str_is(NAN, "NaN"); str_is(INFINITY, "Infinity");
    str_is(-INFINITY, "-Infinity"); str_is(123.0, "123"); str_is(1e21, "1e+21"); str_is(1e20, "100000000000000000000");
    str_is(0.000001, "0.000001"); str_is(1e-7, "1e-7"); str_is(1.5e-7, "1.5e-7"); str_is(DBL_TRUE_MIN, "5e-324");
    str_is(DBL_MAX, "1.7976931348623157e+308"); str_is(1.0 / 3, "0.3333333333333333"); str_is(9007199254740992.0, "9007199254740992");
    str_is(-1.25, "-1.25"); str_is(2.2250738585072014e-308, "2.2250738585072014e-308"); str_is(123456789012345680000.0, "123456789012345680000");
    str_is(0.1 + 0.2, "0.30000000000000004"); str_is(100.0, "100"); str_is(1e100, "1e+100");
    for (int i = 0; i < nspec; i++) str_one(specials[i]);
    /* every power of two */
    for (int e = -1074; e <= 1023; e++) str_one(ldexp(1.0, e));
    const char* texts[] = {
        "0", "-0", "1", "+1", "-1", "0.1", ".5", "5.", "-.5e-3", "+1E+2", "  12  ", "\t3.25\n", "1e400", "-1e400", "1e-400",
        "Infinity", "-Infinity", "+Infinity", "123456789012345678901234567890", "1.7976931348623157e308",
        "1.7976931348623158e308", "1.7976931348623159e308", "2.2250738585072011e-308", "2.2250738585072012e-308",
        "4.9406564584124654e-324", "2.4703282292062327e-324", "2.4703282292062328e-324", "2.47032822920623272088e-324",
        "9007199254740993", "9007199254740992.5", "9007199254740993.000000000000000000000000001", "0.30000000000000004",
        "1e22", "1e23", "1e-22", "1e-23", "123456789012345e10", "123456789012345e-10", "1234567890123456e-10",
        "00000.000001234e5", "1e0000000000000000005", "0e999999999", "0.0000000000000000000000000000000000001e37",
        "3.141592653589793238462643383279502884197169399375105820974944592307816406286",
    };
    for (size_t i = 0; i < sizeof texts / sizeof texts[0]; i++) parse_one(texts[i]);
    parse_is("NaN", NAN); parse_is("-NaN", NAN); parse_is("", NAN); parse_is("abc", NAN); parse_is("1e", NAN); parse_is(".", NAN);
    parse_is("1x", NAN); parse_is("0x10", NAN); parse_is("1.2.3", NAN); parse_is("- 1", NAN); parse_is("infinity", NAN);
    /* a long one: 1 followed by 900 zeros and a 1 after the point, then
     * exactly halfway cases written out in full */
    static char big[20000];
    strcpy(big, "1"); for (int i = 0; i < 900; i++) strcat(big, "0"); strcat(big, ".000000001e-890"); parse_one(big);
    strcpy(big, "0."); for (int i = 0; i < 330; i++) strcat(big, "0"); strcat(big, "247"); parse_one(big);
    for (int i = 0; i < 300; i++) {
        /* the exact midpoint between a double and the next, every digit */
        double x = i < 100 ? rnd_normal(-1022, 1023) : i < 200 ? rnd_normal(-60, 60) : dbl(rnd() & 0x000FFFFFFFFFFFFFull);
        x = fabs(x);
        long double mid = ((long double)x + (long double)nextafter(x, INFINITY)) / 2;
        snprintf(big, sizeof big, "%.1100Le", mid);
        char* e = strchr(big, 'e'); char* z = e; while (z[-1] == '0') z--;
        memmove(z, e, strlen(e) + 1);
        parse_one(big);
        /* and just above and below it: a 1 far down */
        char* e2 = strchr(big, 'e'); char tail[16]; strcpy(tail, e2);
        strcpy(e2, "000000000000000000001"); strcat(big, tail); parse_one(big);
    }
    for (long i = 0; i < sN; i++) {
        double x = rnd_any((int)(rnd() % 8));
        if (isnan(x)) continue;
        str_one(x);
        char buf[128];
        int p = 1 + (int)(rnd() % 25);
        snprintf(buf, sizeof buf, "%.*e", p, x); parse_one(buf);
        snprintf(buf, sizeof buf, "%.17g", x); parse_one(buf);
        /* random digits, random exponent */
        int nd = 1 + (int)(rnd() % 40), k = 0;
        for (int j = 0; j < nd; j++) buf[k++] = (char)('0' + rnd() % 10);
        k += sprintf(buf + k, "e%d", (int)(rnd() % 700) - 350);
        buf[k] = 0; parse_one(buf);
    }
    printf("  %d checks, %d failed\n", checks, fails);
    printf("f64: NB instructions: str %ld average, %ld most; parse %ld average, %ld most\n",
           str_insn / (str_n ? str_n : 1), str_max, parse_insn / (parse_n ? parse_n : 1), parse_max);
    /* the common short cases */
    str_insn = str_n = parse_insn = parse_n = 0;
    char b[80];
    nb_str(0.1, b); nb_str(123.0, b); nb_str(3.14159, b); nb_str(-2.5e-3, b); nb_str(1e21, b);
    nb_parse_text("0.1"); nb_parse_text("123"); nb_parse_text("3.14159"); nb_parse_text("-2.5e-3"); nb_parse_text("1e21");
    printf("  for 0.1 123 3.14159 -2.5e-3 1e21: str %ld average, parse %ld average\n", str_insn / str_n, parse_insn / parse_n);
}

/* NB instructions for the common case: both operands normal numbers of
 * moderate size (the average over random ones), and the average over
 * every random case above */
static void insn_report(void) {
    static const char* names[] = { "add", "sub", "mul", "div", "sqrt", "rem" };
    printf("f64: NB instructions, average over all the cases above\n");
    for (int s = 0; s < 6; s++)
        if (insn_n[s]) printf("  %-5s %7.1f\n", names[s], (double)insn_sum[s] / insn_n[s]);
    memset(insn_sum, 0, sizeof insn_sum); memset(insn_n, 0, sizeof insn_n);
    for (int i = 0; i < 2000; i++) {
        double a = rnd_normal(-20, 20), b = rnd_normal(-20, 20);
        op2("f64_add", a, b, 0); op2("f64_sub", a, b, 1); op2("f64_mul", a, b, 2);
        op2("f64_div", a, b, 3); op1("f64_sqrt", fabs(a), 4);
    }
    printf("f64: NB instructions, both normal (2^-20 .. 2^20), average\n");
    for (int s = 0; s < 5; s++) printf("  %-5s %7.1f\n", names[s], (double)insn_sum[s] / insn_n[s]);
    static const char* more[] = { "f64_lt", "f64_eq", "f64_floor", "f64_to_s32_trunc", "f64_from_s32", "f64_toint32" };
    for (int k = 0; k < 6; k++) {
        long sum = 0;
        for (int i = 0; i < 1000; i++) {
            double a = rnd_normal(-20, 20), b = rnd_normal(-20, 20);
            if (k < 2) test2(more[k], a, b);
            else if (k == 4) { int32_t v = (int32_t)rnd(); call(more[k], &v, 1); }
            else test1(more[k], a);
            sum += last.insn_count;
        }
        printf("  %-17s %5.1f\n", more[k] + 4, sum / 1000.0);
    }
}

int main(int argc, char** argv) {
    if (argc < 2) { printf("usage: f64test f64.nb [N]\n"); return 2; }
    long N = argc > 2 ? atol(argv[2]) : 100000;
    FILE* f = fopen(argv[1], "rb"); if (!f) { printf("no %s\n", argv[1]); return 2; }
    static char src[1 << 20]; size_t n = fread(src, 1, sizeof src - 1, f); src[n] = 0; fclose(f);
    nb_module* m = nb_parse(src, argv[1]);
    if (!m || nb_module_error_count(m)) { printf("parse failed\n"); return 1; }
    nb_bytecode* bc = nb_emit_bytecode(m, 1);
    P = nb_program_link(bc, 0, 0);
    if (!P) { printf("link failed\n"); return 1; }
    const nb_meta* meta = nb_module_meta(m); if (meta && meta->memory > 0) nb_program_set_initial_pages(P, meta->memory);
#ifdef F64_NATIVE
    PI = nb_program_link(bc, 0, 0);
    if (meta && meta->memory > 0) nb_program_set_initial_pages(PI, meta->memory);
    nb_native_info ni;
    int nn = nb_program_compile_native(P, &ni);
    printf("f64: native code, %d of %d functions (%s)\n", nn, ni.n_funcs, nn == ni.n_funcs ? "all" : ni.reason);
    if (nn != ni.n_funcs) fails++;
#endif
    spec_init();

    printf("f64: arithmetic, special values (%d x %d)\n", nspec, nspec);
    for (int i = 0; i < nspec; i++) {
        one(specials[i]);
        for (int j = 0; j < nspec; j++) { arith(specials[i], specials[j]); arith_more(specials[i], specials[j]); }
    }
    printf("f64: arithmetic, %ld random cases each\n", N);
    for (long i = 0; i < N; i++) {
        double a = rnd_any((int)(rnd() % 8)), b;
        if (i & 1) b = rnd_near(a); else b = rnd_any((int)(rnd() % 8));
        arith(a, b);
        if (i % 4 == 0) arith_more(a, b);
        one(a);
        one(fabs(a));
        if (i % 4 == 1) {
            /* exact quotients and roots (their remainder is 0, the
             * rounding bits sit on a boundary), and one bit off them */
            double q = ldexp((double)(int32_t)(rnd() >> (rnd() % 32)), (int)(rnd() % 40) - 20);
            double d = rnd_normal(-200, 200), p = q * d;
            arith(p, d); arith(nextafter(p, INFINITY), d); arith(nextafter(p, -INFINITY), d);
            double r = ldexp((double)(rnd() >> 38), (int)(rnd() % 200) - 100), r2 = r * r;
            one(r2); one(nextafter(r2, INFINITY)); one(nextafter(r2, 0));
        }
    }
    printf("  %d checks, %d failed\n", checks, fails);
    conversions(N);
    text(N);
    insn_report();
    return fails ? 1 : 0;
}
