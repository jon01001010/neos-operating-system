/* p34: big switches. A state machine driven by a 500-case switch (each
 * case does its own thing and picks the next state), a 1000-case switch,
 * a switch on strings by their hash (FNV-1a, the cases are the words'
 * hashes: sparse, so clang compares instead of a table), and a switch
 * with ranges of cases sharing code (GNU case ranges). */
static unsigned acc;
static int mix0(int n) { acc = acc * 31 + (unsigned)n; return (n * 7 + 3) % 500; }
static int mix1(int n) { acc ^= (unsigned)n << (n & 15); return (n * 13 + 1) % 500; }
static int mix2(int n) { acc += acc >> 3; acc += (unsigned)n; return (n + 101) % 500; }
static int mix3(int n) { acc = (acc << 5 | acc >> 27) ^ (unsigned)n; return (n * 3) % 500; }
static int mix4(int n) { acc -= (unsigned)n * 2654435761u; return (499 - n); }
/* each case calls one of five functions chosen by the case number and
 * adds its own constant: clang cannot make a lookup table of it */
#define C1(n) case n: s = (n) % 5 == 0 ? mix0(n) : (n) % 5 == 1 ? mix1(n) : (n) % 5 == 2 ? mix2(n) : (n) % 5 == 3 ? mix3(n) : mix4(n); \
                      acc += (n) * 0x9E37u; break;
#define C10(n) C1(n##0) C1(n##1) C1(n##2) C1(n##3) C1(n##4) C1(n##5) C1(n##6) C1(n##7) C1(n##8) C1(n##9)
#define C100(n) C10(n##0) C10(n##1) C10(n##2) C10(n##3) C10(n##4) C10(n##5) C10(n##6) C10(n##7) C10(n##8) C10(n##9)
static int step(int s) {
    switch (s) {
    C10() C10(1) C10(2) C10(3) C10(4) C10(5) C10(6) C10(7) C10(8) C10(9)
    C100(1) C100(2) C100(3) C100(4)
    default: s = 0; acc = ~acc;
    }
    return s;
}
int machine(int start, int steps) {
    acc = 1;
    int s = start;
    for (int i = 0; i < steps; i++) s = step(s);
    return (int)(acc ^ (unsigned)s);
}
int one_step(int s) { acc = 7; return step(s) * 1000 + (int)(acc & 511); }

/* a 1000-case switch: the cases' code differs by more than a constant */
#define K1(n) case n: r = (n) % 3 == 0 ? x * (n) : (n) % 3 == 1 ? x + (n) * (n) : (x ^ (n)) - (n) / 2; break;
#define K10(n) K1(n##0) K1(n##1) K1(n##2) K1(n##3) K1(n##4) K1(n##5) K1(n##6) K1(n##7) K1(n##8) K1(n##9)
#define K100(n) K10(n##0) K10(n##1) K10(n##2) K10(n##3) K10(n##4) K10(n##5) K10(n##6) K10(n##7) K10(n##8) K10(n##9)
static int sel(int c, int x) {
    int r;
    switch (c) {
    K10() K10(1) K10(2) K10(3) K10(4) K10(5) K10(6) K10(7) K10(8) K10(9)
    K100(1) K100(2) K100(3) K100(4) K100(5) K100(6) K100(7) K100(8) K100(9)
    default: r = -1;
    }
    return r;
}
int sel1000(int c, int x) { return sel(c, x); }
int sel_sum(int x) { int s = 0; for (int c = -3; c < 1003; c += 7) s += sel(c, x); return s; }

/* a switch on strings, by hash */
static unsigned fnv(const char *s) { unsigned h = 2166136261u; while (*s) { h ^= (unsigned char)*s++; h *= 16777619u; } return h; }
static int keyword(const char *w) {
    switch (fnv(w)) {
    case 0x39386e06u: return 1;  /* "if" */
    case 0xbdbf5bf0u: return 2;  /* "else" */
    case 0x0dc628ceu: return 3;  /* "while" */
    case 0xacf38390u: return 4;  /* "for" */
    case 0x85ee37bfu: return 5;  /* "return" */
    case 0xc9648178u: return 6;  /* "break" */
    case 0x93e05f71u: return 7;  /* "switch" */
    case 0x9b2538b1u: return 8;  /* "case" */
    default: return 0;
    }
}
static const char *const WORDS[12] = { "if", "else", "while", "for", "return", "break", "switch", "case", "x", "iff", "", "goto" };
int word_hash(int k) { return (int)fnv(WORDS[(unsigned)k % 12]); }
int is_keyword(int k) { return keyword(WORDS[(unsigned)k % 12]); }
int keywords_in(int n) { int s = 0; for (int i = 0; i < n; i++) s = s * 3 + keyword(WORDS[i % 12]); return s; }

/* ranges of cases sharing code */
int classify(int c) {
    switch (c) {
    case '0' ... '9': return 1;
    case 'a' ... 'z': return 2;
    case 'A' ... 'Z': return 3;
    case ' ': case '\t': case '\n': return 4;
    case '+': case '-': case '*': case '/': return 5;
    case 128 ... 255: return 6;
    default: return 0;
    }
}
int classify_all(void) { int h = 0; for (int c = 0; c < 300; c++) h = h * 7 + classify(c); return h; }
