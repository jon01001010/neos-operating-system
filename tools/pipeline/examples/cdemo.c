/* cdemo.c: a small C library, translated into the NEos module cdemo.nb
 * by tools/pipeline/c2nb.sh (sh tools/pipeline/c2nb.sh -o
 * modules/demo/cdemo.nb tools/pipeline/examples/cdemo.c). Try it in the
 * terminal: call cdemo_gcd 84 36, call cdemo_isqrt 1000000,
 * call cdemo_day_letters 3, read cdemo. */

/* the greatest common divisor (Euclid) */
int gcd(int a, int b) {
    if (a < 0) a = -a;
    if (b < 0) b = -b;
    while (b) {
        int t = a % b;
        a = b;
        b = t;
    }
    return a;
}

/* the whole square root, by Newton's steps */
int isqrt(int n) {
    if (n < 2) return n < 0 ? -1 : n;
    unsigned x = (unsigned)n, y = (x + 1) / 2;
    while (y < x) {
        x = y;
        y = (x + (unsigned)n / x) / 2;
    }
    return (int)x;
}

/* CRC-8 (polynomial 0x07) of the 4 bytes of n, with a table */
static const unsigned char crc8_table[16] = {
    0x00, 0x07, 0x0e, 0x09, 0x1c, 0x1b, 0x12, 0x15,
    0x38, 0x3f, 0x36, 0x31, 0x24, 0x23, 0x2a, 0x2d,
};
int crc8(int n) {
    unsigned c = 0;
    for (int i = 0; i < 4; i++) {
        c ^= ((unsigned)n >> (8 * i)) & 0xff;
        c = ((c << 4) ^ crc8_table[c >> 4]) & 0xff;
        c = ((c << 4) ^ crc8_table[c >> 4]) & 0xff;
    }
    return (int)c;
}

/* the days of the week: how many letters day d (0 = Monday) has */
static const char *const days[7] = {
    "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday",
};
int day_letters(int d) {
    const char *s = days[((d % 7) + 7) % 7];
    int n = 0;
    while (s[n]) n++;
    return n;
}

/* a running total kept between calls (the module's memory keeps it) */
static int total;
int add_to_total(int x) {
    total += x;
    return total;
}
