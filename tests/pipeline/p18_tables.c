/* p18: global data tables: a CRC table made at run time, constant
 * tables, a table of constant strings, initialised mutable data */
static unsigned crc_table[256];
static int crc_ready;
static void crc_init(void) {
    for (unsigned i = 0; i < 256; i++) {
        unsigned c = i;
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crc_table[i] = c;
    }
    crc_ready = 1;
}
static const char message[] = "The quick brown fox jumps over the lazy dog";
int crc_of_message(int n) {
    if (!crc_ready) crc_init();
    unsigned c = 0xFFFFFFFFu;
    for (int i = 0; i < n && message[i]; i++) c = crc_table[(c ^ (unsigned char)message[i]) & 0xFF] ^ (c >> 8);
    return (int)(c ^ 0xFFFFFFFFu);
}
static const unsigned short primes[] = { 2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47, 53, 59, 61, 65521 };
int prime_at(int i) { return primes[(unsigned)i % (sizeof primes / sizeof primes[0])]; }
static const char *const months[12] = { "January", "February", "March", "April", "May", "June", "July",
                                        "August", "September", "October", "November", "December" };
int month_letter(int m, int k) { const char *s = months[(unsigned)m % 12]; int i = 0; while (s[i] && i < k) i++; return s[i]; }
static int scores[5] = { 90, -3, 77, 1000000, 5 };
int score_add(int i, int v) { scores[(unsigned)i % 5] += v; return scores[(unsigned)i % 5]; }
static const signed char deltas[8] = { -1, 0, 1, 1, 1, 0, -1, -1 };
int walk(int steps) { int x = 0, y = 0; for (int i = 0; i < steps; i++) { x += deltas[i & 7]; y += deltas[(i + 2) & 7]; } return x * 1000 + y; }
