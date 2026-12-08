/* p14: string functions written here (no libc) */
static int my_strlen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static int my_strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}
static char *my_strcpy(char *d, const char *s) { char *r = d; while ((*d++ = *s++)) ; return r; }
static void my_reverse(char *s) {
    int n = my_strlen(s);
    for (int i = 0, j = n - 1; i < j; i++, j--) { char t = s[i]; s[i] = s[j]; s[j] = t; }
}
static int my_atoi(const char *s) {
    int sign = 1, v = 0;
    while (*s == ' ') s++;
    if (*s == '-') { sign = -1; s++; } else if (*s == '+') s++;
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return sign * v;
}
static char work[64];
static const char *words[] = { "apple", "banana", "cherry", "date", "elderberry", "fig" };
int word_len(int i) { return my_strlen(words[i % 6]); }
int word_cmp(int i, int j) { int c = my_strcmp(words[i % 6], words[j % 6]); return c < 0 ? -1 : c > 0; }
int reversed_first(int i) { my_strcpy(work, words[i % 6]); my_reverse(work); return work[0] * 256 + work[1]; }
int number(int i) {
    static const char *nums[] = { "42", "  -17", "+300", "12abc", "-2147483647", "" };
    return my_atoi(nums[i % 6]);
}
int itoa_len(int v) {
    char buf[16]; int n = 0; unsigned u = v < 0 ? -(unsigned)v : (unsigned)v;
    do { buf[n++] = (char)('0' + u % 10); u /= 10; } while (u);
    if (v < 0) buf[n++] = '-';
    buf[n] = 0;
    my_reverse(buf);
    return my_strlen(buf) * 1000 + buf[0];
}
