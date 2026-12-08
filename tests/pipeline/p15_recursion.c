/* p15: recursion, deep and branching; a C stack frame each call */
int depth_sum(int n) { volatile int pad[4]; pad[0] = n; return n <= 0 ? 0 : pad[0] + depth_sum(n - 1); }
int fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
int ack(int m, int n) {
    if (m == 0) return n + 1;
    if (n == 0) return ack(m - 1, 1);
    return ack(m - 1, ack(m, n - 1));
}
static int is_odd(int n);
static int is_even(int n) { return n == 0 ? 1 : is_odd(n - 1); }
static int is_odd(int n) { return n == 0 ? 0 : is_even(n - 1); }
int parity(int n) { return is_even(n); }
