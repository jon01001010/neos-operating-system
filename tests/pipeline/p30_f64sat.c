/* p30: the saturating conversions WebAssembly has for clang's
 * -mnontrapping-fptoint (i32/i64.trunc_sat_f64_s/u, i64.trunc_sat_f32_s/u):
 * the same f64.nb functions as the plain ones (they saturate too). C
 * leaves out-of-range undefined, so the calls stay in range; f64.nb's
 * saturation itself is tested in tests/test_f64.c.
// C2NB_OPT: -O2 -fno-inline -fno-unroll-loops -mnontrapping-fptoint
 */
typedef long long i64;
typedef unsigned long long u64;
int d2i(double x) { return (int)x; }
unsigned d2u(double x) { return (unsigned)x; }
i64 d2l(double x) { return (i64)x; }
u64 d2ul(double x) { return (u64)x; }
i64 f2l(float x) { return (i64)x; }
u64 f2ul(float x) { return (u64)x; }
/* a sum of truncated parts, to see them in a loop */
int trunc_sum(double x, int n) { int s = 0; for (int i = 0; i < n; i++) { s += (int)x; x *= 1.5; } return s; }
