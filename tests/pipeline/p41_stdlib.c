/* p41: stdlib.h's numbers and sorting (musl's strtol, strtod, atoi, qsort,
 * bsearch, abs, div; translated into the module) against this computer's
 * C library: edge inputs (overflow, bases, signs, spaces, hex floats,
 * subnormals, "inf", "nan", rounding ties). */
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <assert.h>

static const char *ints[] = {
    "0", "42", "  -17", "+300", "12abc", "-2147483648", "2147483647", "2147483648", "-2147483649",
    "0x1F", "0X7fffffff", "077", "z", "", "   ", "-", "+0x", "99999999999999999999", "-9223372036854775808",
    "9223372036854775807", "9223372036854775808", "0b101", "  +0012", "1e5", "\t\n 7",
};
#define NI (int)(sizeof ints / sizeof *ints)

/* strtol in a base: value, how far it read, errno (ERANGE or not) */
int parse_l(int i, int base)
{
    char *end;
    errno = 0;
    long v = strtol(ints[(unsigned)i % NI], &end, base);
    int e = errno == ERANGE;
    /* long is 32 bits on wasm32 and 64 here: compare as the 32-bit
     * answer would be (clamped) */
    if (v > 2147483647L) { v = 2147483647L; e = 1; }
    if (v < -2147483647L - 1) { v = -2147483647L - 1; e = 1; }
    return (int)(v % 1000003) * 100 + (int)(end - ints[(unsigned)i % NI]) * 2 + e;
}
long long parse_ll(int i, int base)
{
    char *end;
    errno = 0;
    long long v = strtoll(ints[(unsigned)i % NI], &end, base);
    return v ^ ((long long)(end - ints[(unsigned)i % NI]) << 56) ^ ((long long)(errno == ERANGE) << 62);
}
long long parse_ull(int i, int base)
{
    char *end;
    errno = 0;
    unsigned long long v = strtoull(ints[(unsigned)i % NI], &end, base);
    return (long long)(v * 31 + (unsigned long long)(end - ints[(unsigned)i % NI]) + (errno == ERANGE ? 7 : 0));
}
int parse_ul32(int i)
{
    /* strtoul's 32-bit wrap rules, through unsigned long long so both sides agree */
    char *end;
    unsigned long long v = strtoull(ints[(unsigned)i % NI], &end, 0);
    return (int)(unsigned)v ^ (int)(end - ints[(unsigned)i % NI]);
}
int atoi_of(int i) { return atoi(ints[(unsigned)i % NI]) ^ (int)atoll(ints[(unsigned)i % NI]); }

static const char *dbls[] = {
    "0", "0.1", "-0.0", "1e21", "5e-324", "4.9e-324", "2e-324", "1e-400", "1.7976931348623157e308", "1.8e308",
    "inf", "-INFINITY", "nan", "NaN(123)", "0x1p-1074", "0x1.fffffffffffffp1023", "0X1.8P+1", "  +3.14159abc",
    "9007199254740993", "9007199254740992.5", "2.2250738585072011e-308", "123456789012345678901234567890",
    "0.000000000000000000000000000001", ".5", "5.", "e5", "-.e1", "1e", "1e+", "0x", "100000000000000000000000",
    "3.4028235677973366e38", "1.00000000000000011102230246251565404236316680908203125",
};
#define ND (int)(sizeof dbls / sizeof *dbls)
double parse_d(int i)
{
    return strtod(dbls[(unsigned)i % ND], 0);
}
int parse_d_end(int i)
{
    char *end;
    errno = 0;
    strtod(dbls[(unsigned)i % ND], &end);
    /* ERANGE only where both C libraries agree: a result that is 0 or
     * infinite (for a subnormal result C leaves it to the library) */
    int e = (i == 7 || i == 9) && errno == ERANGE;
    return (int)(end - dbls[(unsigned)i % ND]) * 2 + e;
}
float parse_f(int i)
{
    return strtof(dbls[(unsigned)i % ND], 0);
}
double atof_of(int i) { return atof(dbls[(unsigned)i % ND]); }

static int up(const void *a, const void *b) { int x = *(const int *)a, y = *(const int *)b; return (x > y) - (x < y); }
static int down(const void *a, const void *b) { return up(b, a); }
static int bystr(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

/* qsort n numbers (n up to 1000), ascending or descending; a checksum of the order */
int sorts(int n, int dir)
{
    static int a[1000];
    unsigned r = 12345;
    if (n > 1000) n = 1000;
    for (int i = 0; i < n; i++) { r = r * 1103515245 + 12345; a[i] = (int)(r >> 8) % 1000 - 500; }
    qsort(a, (size_t)n, sizeof *a, dir ? down : up);
    int s = 0, ok = 1;
    for (int i = 0; i < n; i++) { s = s * 31 + a[i]; if (i && (dir ? a[i] > a[i - 1] : a[i] < a[i - 1])) ok = 0; }
    return s * 2 + ok;
}
/* strings sorted, then found with bsearch */
int finds(int k)
{
    static const char *w[] = { "pear", "apple", "fig", "kiwi", "banana", "cherry", "date", "grape", "lime", "mango" };
    const char *s[10];
    memcpy(s, w, sizeof s);
    qsort(s, 10, sizeof *s, bystr);
    const char *key = w[(unsigned)k % 10];
    const char **f = bsearch(&key, s, 10, sizeof *s, bystr);
    const char *miss = "zzz";
    const char **g = bsearch(&miss, s, 10, sizeof *s, bystr);
    return (f ? (int)(f - s) : -1) * 100 + (g ? 1 : 0) * 10 + (s[0][0] == 'a');
}
int absdiv(int a, int b)
{
    div_t d = div(a, b ? b : 1);
    ldiv_t l = ldiv(a, b ? b : 1);
    lldiv_t q = lldiv((long long)a * 1000003LL, b ? b : 1);
    return abs(a) ^ (int)labs(a) ^ (int)llabs((long long)a * 3) ^ d.quot ^ (d.rem << 8) ^ (int)l.quot ^ (int)q.quot ^ (int)(q.rem << 4);
}

/* assert: a false condition says so on the terminal and stops the call
 * (NEos: a trap in __assert_fail; libc/src/neos/assert.c) */
int checked(int x) { assert(x > 0); return x * 2; }
