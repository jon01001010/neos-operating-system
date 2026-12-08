/* p22: float (f32) ops NB has no opcode for: floor, ceil, trunc,
 * nearest, copysign, unsigned conversions; and the ones it has */
float f_floor(float x) { return __builtin_floorf(x); }
float f_ceil(float x) { return __builtin_ceilf(x); }
float f_trunc(float x) { return __builtin_truncf(x); }
float f_rint(float x) { return __builtin_rintf(x); }
float f_copysign(float a, float b) { return __builtin_copysignf(a, b); }
float f_abs(float x) { return __builtin_fabsf(x); }
float f_sqrt(float x) { return __builtin_sqrtf(x); }
float f_u2f(int x) { return (float)(unsigned)x; }
int f_f2u(float x) { return (int)(unsigned)x; }
int f_f2i(float x) { return (int)x; }
float f_poly(float x, float a, float b) { return (x * a + b) / (x - 2.5f); }
float f_bits(int b) { union { int i; float f; } u; u.i = b; return u.f * 2.0f; }
int f_tobits(float f) { union { int i; float f; } u; u.f = f; return u.i ^ 1; }
float f_minmax(float a, float b, float c) { float lo = a < b ? a : b; float hi = a > c ? a : c; return lo * 100.0f + hi; }
int f_cmp(float a, float b) { return (a < b) + (a <= b) * 2 + (a == b) * 4 + (a != b) * 8 + (a > b) * 16 + (a >= b) * 32; }
float f_inf(int k) { return k ? 1.0f / 0.0f : -__builtin_inff(); }
