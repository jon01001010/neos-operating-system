/* p2: a loop summing an array in linear memory */
int sum(const int *a, int n) {
    int s = 0;
    for (int i = 0; i < n; i++) s += a[i];
    return s;
}
/* fill and sum an array kept in the module's own memory (.bss) */
static int buf[64];
int fill_sum(int n) {
    if (n > 64) n = 64;
    for (int i = 0; i < n; i++) buf[i] = i * 3 + 1;
    return sum(buf, n);
}
