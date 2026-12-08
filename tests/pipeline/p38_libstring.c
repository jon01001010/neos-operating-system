/* p38: the C library's string.h, strings.h and ctype.h (part 6: musl's,
 * translated into the module with the program) against this computer's
 * C library. Each test builds a string in `out` and returns it (piperun's
 * `s` calls compare the text) or returns a number. */
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <stdlib.h>

static char out[512];
static const char *words[] = { "apple", "banana", "cherry", "", "Banana split", "a\tb c\nd", "x" };
#define W(i) words[(unsigned)(i) % 7]

int lens(int i) { return (int)strlen(W(i)) * 100 + (int)strnlen(W(i), 3); }
int cmps(int i, int j) {
    int a = strcmp(W(i), W(j)), b = strncmp(W(i), W(j), 2), c = strcasecmp(W(i), W(j)), d = strncasecmp(W(i), W(j), 3);
    return (a > 0) - (a < 0) + 3 * ((b > 0) - (b < 0)) + 9 * ((c > 0) - (c < 0)) + 27 * ((d > 0) - (d < 0));
}
const char *copies(int i) {
    char t[64];
    strcpy(out, "[");
    strcat(out, W(i));
    strncat(out, "]--------", 4);
    memset(t, 0, sizeof t);
    strncpy(t, W(i + 1), 4);
    strcat(out, t);
    char *e = stpcpy(out + strlen(out), "|");
    stpncpy(e, "abcdef", (size_t)(i % 7));
    e[i % 7] = 0;
    return out;
}
int finds(int i) {
    const char *s = "the quick brown fox jumps over the lazy dog";
    const char *keys[] = { "fox", "the", "dog", "cat", "", "o", "lazy dog" };
    const char *k = keys[(unsigned)i % 7];
    const char *p = strstr(s, k);
    int r = p ? (int)(p - s) : -1;
    const char *c = strchr(s, k[0] ? k[0] : 'q'), *rc = strrchr(s, k[0] ? k[0] : 'q');
    return r * 10000 + (c ? (int)(c - s) : 99) * 100 + (rc ? (int)(rc - s) : 99);
}
int spans(int i) {
    const char *s = W(i + 5);
    return (int)strspn("aaabbbcccx", "ab") * 1000 + (int)strcspn(s, " \t\n") * 10 +
           (strpbrk(s, "nt") ? (int)(strpbrk(s, "nt") - s) : 9);
}
int mems(int n) {
    unsigned char a[300], b[300];
    for (int k = 0; k < 300; k++) a[k] = (unsigned char)(k * 7 + n);
    memcpy(b, a, 300);
    memmove(a + 3, a, 200);               /* overlapping, upward */
    memmove(b, b + 5, 250);               /* overlapping, downward */
    memset(a + 250, 0xAB, 40);
    int s = 0;
    for (int k = 0; k < 300; k++) s = s * 31 + a[k] + 7 * b[k];
    s += memcmp(a, b, 300) > 0 ? 1 : memcmp(a, b, 300) < 0 ? 2 : 3;
    const unsigned char *m = memchr(a, 0xAB, 300);
    return s ^ (m ? (int)(m - a) : -1);
}
const char *tokens(int i) {
    char buf[96], *save;
    strcpy(buf, i & 1 ? "  one, two;;three ,four  " : "alpha beta,gamma;");
    out[0] = 0;
    for (char *t = strtok_r(buf, " ,;", &save); t; t = strtok_r(NULL, " ,;", &save)) {
        strcat(out, "<");
        strcat(out, t);
        strcat(out, ">");
    }
    strcpy(buf, "a=1&b=22&&c=333");
    for (char *t = strtok(buf, "&"); t; t = strtok(NULL, "&")) { strcat(out, t); strcat(out, ";"); }
    return out;
}
const char *dups(int i) {
    char *a = strdup(W(i)), *b = strndup("abcdefghij", (size_t)i);
    strcpy(out, a);
    strcat(out, "+");
    strcat(out, b);
    free(a);
    free(b);
    return out;
}
const char *cases(int i) {
    const char *s = i & 1 ? "Hello, World! 123 _x" : "MiXeD cAsE\tTabs";
    int k = 0;
    for (; s[k]; k++) out[k] = (char)(i & 2 ? toupper((unsigned char)s[k]) : tolower((unsigned char)s[k]));
    out[k] = 0;
    return out;
}
/* every ctype class on every byte value: a checksum */
int classes(int which) {
    int s = 0;
    for (int c = -1; c < 256; c++) {
        int v;
        switch (which) {
        case 0: v = isalnum(c); break;   case 1: v = isalpha(c); break;  case 2: v = isdigit(c); break;
        case 3: v = isspace(c); break;   case 4: v = isupper(c); break;  case 5: v = islower(c); break;
        case 6: v = isxdigit(c); break;  case 7: v = isprint(c); break;  case 8: v = ispunct(c); break;
        case 9: v = iscntrl(c); break;   case 10: v = isgraph(c); break; case 11: v = isblank(c); break;
        default: v = toupper(c) ^ (tolower(c) << 1); break;
        }
        s = s * 3 + (which < 12 ? !!v : v);
    }
    return s;
}
