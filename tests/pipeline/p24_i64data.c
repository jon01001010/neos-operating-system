/* p24: 64-bit values in memory: counters, sums, struct fields, arrays,
 * globals, small structs by value, narrow loads widened */
typedef long long i64;
typedef unsigned long long u64;
static u64 counter;
static i64 total = -5;
u64 tick(int n) { counter += (u64)n * 1000000007ULL; return counter; }
i64 add_total(i64 x) { total += x; return total; }

static i64 arr[16];
i64 sum_squares(int n) {
  for (int i = 0; i < n && i < 16; i++) arr[i] = (i64)(i + 1) * 3000000000LL * (i & 1 ? -1 : 1);
  i64 s = 0;
  for (int i = 0; i < n && i < 16; i++) s += arr[i] * (arr[i] >> 20);
  return s;
}
u64 sum_to(u64 n) { u64 s = 0; for (u64 i = 1; i <= n; i++) s += i; return s; }

struct rec { int id; i64 big; unsigned short s; u64 ubig; signed char c; };
static struct rec recs[4];
i64 rec_mix(int k, i64 v) {
  for (int i = 0; i < 4; i++) {
    recs[i].id = i + k; recs[i].big = v * (i + 1); recs[i].s = (unsigned short)(v >> (8 * i));
    recs[i].ubig = (u64)v << i; recs[i].c = (signed char)(v >> 3);
  }
  i64 s = 0;
  for (int i = 0; i < 4; i++) s += recs[i].id + recs[i].big - (i64)recs[i].s + (i64)(recs[i].ubig >> 3) + recs[i].c;
  return s;
}
/* narrow memory values widened to 64 bits, signed and unsigned */
static signed char sc[4] = { -1, 2, -128, 127 };
static short ss[4] = { -1, 300, -32768, 32767 };
static int si[4] = { -1, 70000, -2147483647 - 1, 2147483647 };
static unsigned int ui[4] = { 4294967295u, 7, 2147483648u, 1 };
i64 widen(int i) {
  i &= 3;
  return (i64)sc[i] * 1000000000000LL + (i64)ss[i] * 1000000 + si[i] + (i64)ui[i] + (u64)(unsigned char)sc[i] + (u64)(unsigned short)ss[i];
}
/* stores of 8, 16, 32 bits from a 64-bit value */
static unsigned char b8[8];
static unsigned short b16[4];
static unsigned int b32[2];
u64 split(u64 v) {
  for (int i = 0; i < 8; i++) b8[i] = (unsigned char)(v >> (8 * i));
  for (int i = 0; i < 4; i++) b16[i] = (unsigned short)(v >> (16 * i));
  for (int i = 0; i < 2; i++) b32[i] = (unsigned int)(v >> (32 * i));
  u64 r = 0;
  for (int i = 7; i >= 0; i--) r = (r << 8) | b8[i];
  return r ^ ((u64)b16[3] << 48) ^ ((u64)b32[0] * 3);
}
/* small structs passed by value and returned: on wasm32 clang passes them
 * through memory, and copies an 8-byte struct as one 64-bit load and store
 * (swap: one 64-bit rotation) */
struct pair { int a, b; };
static struct pair mk(int a, int b) { struct pair p = { a, b }; return p; }
static int pair_sum(struct pair p) { return p.a * 3 + p.b; }
static struct pair swap(struct pair p) { struct pair q = { p.b, p.a }; return q; }
int pairs(int a, int b) { struct pair p = mk(a, b); return pair_sum(swap(p)) * 10 + pair_sum(p); }
/* select between 64-bit values, 64-bit through a pointer */
i64 pick(int c, i64 a, i64 b) { return c ? a : b; }
static void put(i64* p, i64 v) { *p = v * 2; }
i64 via_ptr(i64 v) { i64 x; put(&x, v); return x + 1; }
/* int64 <-> int32 */
int narrow(i64 v) { return (int)v; }
unsigned narrowu(u64 v) { return (unsigned)(v >> 16); }
i64 widen_s(int v) { return v; }
u64 widen_u(unsigned v) { return v; }
i64 sx8(i64 v) { return (signed char)v; }
i64 sx16(i64 v) { return (short)v; }
i64 sx32(i64 v) { return (int)v; }
