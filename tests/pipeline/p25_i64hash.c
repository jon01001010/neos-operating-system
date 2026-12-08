/* p25: 64-bit hashing and numbers to text, as real C does them */
typedef unsigned long long u64;
typedef long long i64;
static const char text[] = "The quick brown fox jumps over the lazy dog";
/* FNV-1a, 64-bit */
static u64 fnv1a(const char* s, int n) {
  u64 h = 14695981039346656037ULL;
  for (int i = 0; i < n; i++) { h ^= (unsigned char)s[i]; h *= 1099511628211ULL; }
  return h;
}
u64 fnv_text(int n) { return fnv1a(text, n < 0 ? 0 : n > 43 ? 43 : n); }
/* xorshift64* */
static u64 state = 88172645463325252ULL;
u64 xs_seed(u64 s) { state = s ? s : 1; return state; }
u64 xs_next(void) {
  state ^= state >> 12; state ^= state << 25; state ^= state >> 27;
  return state * 2685821657736338717ULL;
}
u64 xs_many(int n) { u64 x = 0; for (int i = 0; i < n; i++) x ^= xs_next(); return x; }
/* unsigned long long to decimal text, and back */
static char buf[24];
static int utoa(u64 v, char* out) {
  char tmp[21]; int n = 0;
  do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v);
  for (int i = 0; i < n; i++) out[i] = tmp[n - 1 - i];
  out[n] = 0;
  return n;
}
static int itoa64(i64 v, char* out) {
  if (v < 0) { out[0] = '-'; return 1 + utoa(0 - (u64)v, out + 1); }
  return utoa((u64)v, out);
}
/* the text's length and a position-weighted sum over its characters */
int utoa_check(u64 v) { int n = utoa(v, buf), s = 0; for (int i = 0; i < n; i++) s += (buf[i] - '0') * (i + 1); return n * 1000 + s; }
int itoa_check(i64 v) { int n = itoa64(v, buf), s = 0; for (int i = 0; i < n; i++) s += buf[i] * (i + 1); return n * 100000 + s; }
static u64 atou(const char* s) { u64 v = 0; while (*s >= '0' && *s <= '9') v = v * 10 + (u64)(*s++ - '0'); return v; }
u64 roundtrip(u64 v) { utoa(v, buf); return atou(buf); }
/* a 64-bit hash of a 64-bit key (splitmix64) */
u64 splitmix(u64 x) {
  x += 0x9E3779B97F4A7C15ULL;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
  return x ^ (x >> 31);
}
