/* p39: printf's formats (musl's vfprintf, translated into the module)
 * against this computer's C library: every conversion with its flags,
 * widths and precisions on edge values (INT_MIN, LLONG_MIN, 0.1, 1e21,
 * 5e-324, NaN, infinities, -0.0, %.17g ...). `s` calls compare the text;
 * `o` calls compare what printf, puts, putchar and fputs printed. */
#include <stdio.h>
#include <limits.h>
#include <float.h>

static char out[512];

static const char *ifmt[] = {
    "%d", "%i", "%5d", "%-5d|", "%05d", "%+d", "% d", "%x", "%X", "%#x", "%o", "%#o", "%u",
    "%.3d", "%.0d", "%8.3d", "%-+8d|", "%hhd", "%hd", "%hhu", "%#X", "%c",
};
const char *fmt_int(int i, int v)
{
    snprintf(out, sizeof out, ifmt[(unsigned)i % (sizeof ifmt / sizeof *ifmt)], v);
    return out;
}

static const long long llv[] = { 0, 1, -1, LLONG_MIN, LLONG_MAX, 1234567890123LL, -9876543210LL, 4294967296LL };
const char *fmt_ll(int i)
{
    long long v = llv[(unsigned)i % 8];
    snprintf(out, sizeof out, "%lld|%lli|%llu|%llx|%llX|%#llo|%20lld|%-20lld|%+lld", v, v, (unsigned long long)v,
             (unsigned long long)v, (unsigned long long)v, (unsigned long long)v, v, v, v);
    return out;
}

static const double dv[] = {
    0.1, 1e21, 5e-324, __builtin_nan(""), __builtin_inf(), -__builtin_inf(), -0.0, 1.0, 123.456, 1e-7,
    0.5, 2.5, 1e300, DBL_MAX, 1.0 / 3, 1e15, 9.5, 0.05, 2.2250738585072014e-308, 100.0,
};
static const char *dfmt[] = {
    "%f", "%.0f", "%.2f", "%.17g", "%g", "%e", "%.3e", "%E", "%G", "%10.4f", "%-12.3e|", "%+.1f", "%#.0f",
    "%.20f", "%.10g", "%#g", "%015.3f", "% .5e", "%.0e", "%.30g",
};
const char *fmt_dbl(int f, int i)
{
    snprintf(out, sizeof out, dfmt[(unsigned)f % (sizeof dfmt / sizeof *dfmt)], dv[(unsigned)i % (sizeof dv / sizeof *dv)]);
    return out;
}
/* %a on normal numbers (glibc and musl write subnormals differently) */
const char *fmt_hex(int i)
{
    static const double hv[] = { 1.0, -2.5, 0.1, 1e300, DBL_MAX, 2.2250738585072014e-308, 0.0, 3.0 };
    double v = hv[(unsigned)i % 8];
    snprintf(out, sizeof out, "%a %A %.3a %.0a", v, v, v, v);
    return out;
}
const char *fmt_str(int i)
{
    static const char *sv[] = { "", "x", "hello", "a longer string here" };
    const char *s = sv[(unsigned)i % 4];
    snprintf(out, sizeof out, "[%s][%10s][%-10s][%.3s][%*.*s][%c%c][%%][%5c]", s, s, s, s, 8, 2, s, 'A' + i, '0' + i, 'z');
    return out;
}
/* snprintf into a short buffer: what it returns (the whole length) and what fits */
int snp(int n)
{
    char b[16] = "################";
    int r = snprintf(b, (size_t)n, "%d-%s-%.2f", 12345, "abcdef", 3.14159);
    int s = 0;
    for (int k = 0; k < 16; k++) s = s * 7 + (unsigned char)b[k];
    return r * 1000 + (s & 511);
}
/* sprintf's count, %n */
int counts(int v)
{
    int n1 = 0, n2 = 0;
    int r = sprintf(out, "%d%n and %x%n.", v, &n1, v, &n2);
    return r * 10000 + n1 * 100 + n2;
}
/* to stdout: printf, puts, putchar, fputs, fprintf; the lines it printed */
int prints(int v)
{
    int r = printf("value %d, hex %#x, %.3f\n", v, v, v / 7.0);
    puts("a line from puts");
    putchar('<'); putchar('>'); putchar('\n');
    fputs("fputs, no newline; ", stdout);
    fprintf(stdout, "then fprintf %s\n", "here");
    printf("%s|%5.1f|%-6s|%c\n", "end", -2.25, "ab", 'Z');
    fflush(stdout);
    return r;
}
