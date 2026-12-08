/* p32: a large table of function pointers: 120 int functions, 24 of
 * long long, 24 of double, 8 of float, mixed in one table (clang gives
 * each its slot in the order the addresses are taken), called through
 * the dispatch function of each type; a pointer kept in a variable, in a
 * struct, compared, passed on; calls through a null pointer, an empty
 * slot and a pointer of the wrong type trap (t lines). */
typedef int (*ifn)(int);
typedef long long (*lfn)(long long, int);
typedef double (*dfn)(double);
typedef float (*ffn)(float, float);

#define I1(n) static int i##n(int x) { return x * (n + 1) + ((n) ^ x) - (x >> ((n) & 7)); }
#define I10(n) I1(n##0) I1(n##1) I1(n##2) I1(n##3) I1(n##4) I1(n##5) I1(n##6) I1(n##7) I1(n##8) I1(n##9)
I10() I10(1) I10(2) I10(3) I10(4) I10(5) I10(6) I10(7) I10(8) I10(9) I10(10) I10(11)
#define A10(n) i##n##0, i##n##1, i##n##2, i##n##3, i##n##4, i##n##5, i##n##6, i##n##7, i##n##8, i##n##9
static const ifn itab[120] = { A10(), A10(1), A10(2), A10(3), A10(4), A10(5),
                               A10(6), A10(7), A10(8), A10(9), A10(10), A10(11) };

#define L1(n) static long long l##n(long long x, int s) { return (x << ((n) % 13)) ^ ((long long)(n) * 0x10000000001LL) ^ (x >> s); }
L1(0) L1(1) L1(2) L1(3) L1(4) L1(5) L1(6) L1(7) L1(8) L1(9) L1(10) L1(11)
L1(12) L1(13) L1(14) L1(15) L1(16) L1(17) L1(18) L1(19) L1(20) L1(21) L1(22) L1(23)
static const lfn ltab[24] = { l0, l1, l2, l3, l4, l5, l6, l7, l8, l9, l10, l11,
                              l12, l13, l14, l15, l16, l17, l18, l19, l20, l21, l22, l23 };

#define D1(n) static double d##n(double x) { return x * (n + 0.5) - (n) / 4.0; }
D1(0) D1(1) D1(2) D1(3) D1(4) D1(5) D1(6) D1(7) D1(8) D1(9) D1(10) D1(11)
D1(12) D1(13) D1(14) D1(15) D1(16) D1(17) D1(18) D1(19) D1(20) D1(21) D1(22) D1(23)
static const dfn dtab[24] = { d0, d1, d2, d3, d4, d5, d6, d7, d8, d9, d10, d11,
                              d12, d13, d14, d15, d16, d17, d18, d19, d20, d21, d22, d23 };

static float f0(float a, float b) { return a + b; }
static float f1(float a, float b) { return a - b; }
static float f2(float a, float b) { return a * b; }
static float f3(float a, float b) { return b != 0.0f ? a / b : 0.0f; }
static float f4(float a, float b) { return a < b ? a : b; }
static float f5(float a, float b) { return a > b ? a : b; }
static float f6(float a, float b) { return a * 2.0f + b; }
static float f7(float a, float b) { return a - b * 0.5f; }
static const ffn ftab[8] = { f0, f1, f2, f3, f4, f5, f6, f7 };

int call_i(int k, int x) { return itab[(unsigned)k % 120](x); }
/* every int function once, the answers mixed */
int sum_i(int x) {
    int s = 0;
    for (int k = 0; k < 120; k++) s = s * 31 + itab[k](x + k);
    return s;
}
long long call_l(int k, long long x, int s) { return ltab[(unsigned)k % 24](x, s & 31); }
long long chain_l(long long x) {
    for (int k = 0; k < 24; k++) x = ltab[k](x, k + 1) + k;
    return x;
}
double call_d(int k, double x) { return dtab[(unsigned)k % 24](x); }
double chain_d(double x) {
    for (int k = 0; k < 24; k++) x = dtab[(k * 7) % 24](x) / 8.0;
    return x;
}
float call_f(int k, float a, float b) { return ftab[(unsigned)k % 8](a, b); }

/* a pointer in a struct, chosen at run time, passed on */
struct op { const char *name; ifn f; int weight; };
static struct op ops[4];
static int apply(ifn f, int x, int n) { for (int i = 0; i < n; i++) x = f(x) & 0xffff; return x; }
void setup(int a, int b, int c, int d) {
    ops[0].f = itab[(unsigned)a % 120]; ops[0].weight = 1;
    ops[1].f = itab[(unsigned)b % 120]; ops[1].weight = 2;
    ops[2].f = itab[(unsigned)c % 120]; ops[2].weight = 3;
    ops[3].f = itab[(unsigned)d % 120]; ops[3].weight = 4;
}
int run_ops(int x) {
    int s = 0;
    for (int i = 0; i < 4; i++) s += ops[i].weight * apply(ops[i].f, x, 3);
    return s;
}
/* pointers compared: which slot holds a function */
int index_of(int k) {
    ifn f = itab[(unsigned)k % 120];
    for (int i = 0; i < 120; i++) if (itab[i] == f) return i;
    return -1;
}
int same_fn(int a, int b) { return itab[(unsigned)a % 120] == itab[(unsigned)b % 120]; }

/* C's undefined behaviour, where WebAssembly traps: the t lines */
int call_raw(int p, int x) { return ((ifn)(unsigned long)p)(x); }
int call_null(int x) { ifn f = 0; if (x > 1000) f = i1; return f(x); }
int call_wrong_type(int x) { return ((ifn)dtab[x & 3])(x); }
