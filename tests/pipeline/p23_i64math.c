/* p23: 64-bit arithmetic, signed and unsigned, on edge values */
typedef long long i64;
typedef unsigned long long u64;
i64 add(i64 a, i64 b) { return a + b; }
i64 sub(i64 a, i64 b) { return a - b; }
i64 mul(i64 a, i64 b) { return (i64)((u64)a * (u64)b); }
i64 divs(i64 a, i64 b) { return b == 0 || (b == -1 && a == (i64)(1ULL << 63)) ? 0 : a / b; }
i64 rems(i64 a, i64 b) { return b == 0 || b == -1 ? 0 : a % b; }
u64 divu(u64 a, u64 b) { return b ? a / b : 0; }
u64 remu(u64 a, u64 b) { return b ? a % b : 0; }
i64 neg(i64 a) { return (i64)(0 - (u64)a); }
/* constants: clang turns these into multiplies and shifts */
u64 div10(u64 a) { return a / 10; }
i64 div7s(i64 a) { return a / 7; }
u64 mod1000(u64 a) { return a % 1000; }
/* shifts by a variable count and by constants */
u64 shl(u64 a, int n) { return a << (n & 63); }
i64 sar(i64 a, int n) { return a >> (n & 63); }
u64 shr(u64 a, int n) { return a >> (n & 63); }
u64 shifts_const(u64 a) { return (a << 3) ^ (a >> 7) ^ (u64)((i64)a >> 40) ^ (a << 32) ^ (a >> 32); }
/* rotations (clang recognises the pattern: i64.rotl / rotr) */
u64 rotl(u64 a, int n) { n &= 63; return (a << n) | (a >> ((64 - n) & 63)); }
u64 rotr(u64 a, int n) { n &= 63; return (a >> n) | (a << ((64 - n) & 63)); }
/* comparisons: 0/1 and a three-way answer */
int lts(i64 a, i64 b) { return a < b; }
int ltu(u64 a, u64 b) { return a < b; }
int les(i64 a, i64 b) { return a <= b; }
int geu(u64 a, u64 b) { return a >= b; }
int cmp3(i64 a, i64 b) { return (a > b) - (a < b); }
int cmp3u(u64 a, u64 b) { return (a > b) - (a < b); }
int eq(i64 a, i64 b) { return a == b; }
int is0(i64 a) { return a == 0; }
i64 max(i64 a, i64 b) { return a > b ? a : b; }
u64 minu(u64 a, u64 b) { return a < b ? a : b; }
/* bits */
int clz(u64 a) { return a ? __builtin_clzll(a) : 64; }
int ctz(u64 a) { return a ? __builtin_ctzll(a) : 64; }
int pop(u64 a) { return __builtin_popcountll(a); }
u64 bitops(u64 a, u64 b) { return (a & b) ^ (a | ~b) ^ (a ^ (b >> 1)); }
