/* p29: conversions between double and int, unsigned, long long,
 * unsigned long long and float, both ways, on edge values (2^31, 2^32,
 * 2^53, 2^63, 2^64, negatives, NaN, the infinities); the double's bits
 * as a 64-bit number and back. C leaves a conversion out of range
 * undefined: the _sat versions say in C what happens there. */
typedef long long i64;
typedef unsigned long long u64;
int to_int(double x) { return (int)x; }
unsigned to_uns(double x) { return (unsigned)x; }
i64 to_ll(double x) { return (i64)x; }
u64 to_ull(double x) { return (u64)x; }
int int_sat(double x) { return x != x ? 0 : x >= 2147483648.0 ? 2147483647 : x <= -2147483649.0 ? (int)0x80000000u : (int)x; }
unsigned uns_sat(double x) { return !(x > -1.0) ? 0 : x >= 4294967296.0 ? 4294967295u : (unsigned)x; }
i64 ll_sat(double x) { return x != x ? 0 : x >= 9223372036854775808.0 ? 0x7FFFFFFFFFFFFFFFll : x < -9223372036854775808.0 ? (i64)0x8000000000000000ull : (i64)x; }
u64 ull_sat(double x) { return !(x > -1.0) ? 0 : x >= 18446744073709551616.0 ? ~0ull : (u64)x; }
double from_int(int i) { return i; }
double from_uns(unsigned u) { return u; }
double from_ll(i64 i) { return (double)i; }
double from_ull(u64 u) { return (double)u; }
float to_float(double x) { return (float)x; }
double from_float(float f) { return f; }
float ll_to_float(i64 i) { return (float)i; }
float ull_to_float(u64 u) { return (float)u; }
i64 float_to_ll(float f) { return (i64)f; }
u64 float_to_ull(float f) { return (u64)f; }
u64 bits_of(double x) { union { double d; u64 u; } v; v.d = x; return v.u; }
double of_bits(u64 u) { union { double d; u64 u; } v; v.u = u; return v.d; }
/* round trips */
int int_round_trip(int i) { return (int)(double)i == i; }
int ll_round_trip(i64 i) { return (i64)(double)i == i; }
/* a float's value worked on in double, back to float */
float avg_f(float a, float b) { return (float)(((double)a + (double)b) / 2.0); }
double mix(float f, i64 n, unsigned u) { return f * 2.0 + (double)n - u; }
