/* p8: 64-bit math (i64 ops: calls to i64.nb through the kernel) */
long long mul64(long long a, long long b) { return a * b; }
int hi_of_mul(int a, int b) { return (int)(((long long)a * b) >> 32); }
