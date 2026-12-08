/* p6: a local array on the C stack (__stack_pointer) */
__attribute__((noinline)) static void fill(volatile int *a, int n) {
    for (int i = 0; i < n; i++) a[i] = i * i;
}
int stack_sum(int n) {
    volatile int a[32];
    if (n > 32) n = 32;
    fill(a, n);
    int s = 0;
    for (int i = 0; i < n; i++) s += a[i];
    return s;
}
