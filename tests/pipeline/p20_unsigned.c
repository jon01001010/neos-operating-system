/* p20: unsigned compares, division and remainder by constants (clang
 * turns them into multiplies and shifts), signed versions too */
int ucmp(unsigned a, unsigned b) { return (a < b) * 1 + (a <= b) * 2 + (a > b) * 4 + (a >= b) * 8; }
int scmp(int a, int b) { return (a < b) * 1 + (a <= b) * 2 + (a > b) * 4 + (a >= b) * 8; }
unsigned udiv7(unsigned x) { return x / 7; }
unsigned urem10(unsigned x) { return x % 10; }
int sdiv3(int x) { return x / 3; }
int srem5(int x) { return x % 5; }
int sdiv8(int x) { return x / 8; }
unsigned udiv1000(unsigned x) { return x / 1000 + x % 1000; }
int digits(unsigned x) { int n = 0; do { n++; x /= 10; } while (x); return n; }
unsigned umax(unsigned a, unsigned b) { return a > b ? a : b; }
unsigned hash(unsigned x) { x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16; return x; }
