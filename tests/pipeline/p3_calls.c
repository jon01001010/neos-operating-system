/* p3: a function calling another, recursion, unsigned math */
static int sq(int x) { return x * x; }
__attribute__((noinline)) int sumsq(int a, int b) { return sq(a) + sq(b); }
int fact(int n) { return n <= 1 ? 1 : n * fact(n - 1); }
unsigned udiv(unsigned a, unsigned b) { return b ? a / b : 0; }
int gcd(int a, int b) { while (b) { int t = a % b; a = b; b = t; } return a; }
