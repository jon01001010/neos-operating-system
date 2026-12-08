/* p26: 64-bit values through control flow: pointers to functions taking
 * and giving 64-bit numbers, recursion, loops that break with a value,
 * a switch giving 64-bit constants */
typedef long long i64;
typedef unsigned long long u64;
static i64 twice(i64 x) { return x * 2; }
static i64 square(i64 x) { return x * x; }
static i64 minus(i64 x) { return -x; }
static i64 (*const ops[3])(i64) = { twice, square, minus };
i64 apply(int k, i64 x) { return ops[k % 3](x); }
i64 apply_all(i64 x) { for (int k = 0; k < 3; k++) x = ops[k](x) + k; return x; }
u64 fib(int n) { return n < 2 ? (u64)n : fib(n - 1) + fib(n - 2); }
u64 fib_loop(int n) { u64 a = 0, b = 1; while (n-- > 0) { u64 t = a + b; a = b; b = t; } return a; }
/* the first k with 3^k > limit, and 3^k itself in the low bits of the answer */
i64 first_pow(u64 limit) {
  u64 p = 1;
  int k = 0;
  for (;;) {
    if (p > limit) break;
    if (k == 40) return -1;
    p *= 3; k++;
  }
  return (i64)k << 56 | (i64)(p & 0xFFFFFFFFFFFFFFull);
}
i64 table(int k) {
  switch (k) {
  case 0: return 0x123456789ABCDEFLL;
  case 1: return -1;
  case 2: return (i64)1 << 62;
  case 3: return -9223372036854775807LL - 1;
  case 4: return 4294967296LL;
  case 5: return 77;
  default: return k;
  }
}
/* gcd and power with 64-bit numbers */
u64 gcd(u64 a, u64 b) { while (b) { u64 t = a % b; a = b; b = t; } return a; }
u64 powmod(u64 b, u64 e, u64 m) {
  u64 r = 1 % m;
  b %= m;
  while (e) { if (e & 1) r = (r * b) % m; b = (b * b) % m; e >>= 1; }
  return r;
}
