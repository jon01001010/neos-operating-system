/* p43 (the demo modules/demo/jsonfmt.nb, tools/pipeline/examples/jsonfmt.c): a JSON pretty-printer with a numbers report, written as
 * ordinary C against the C library: the parser builds a tree of malloc'd
 * nodes (strdup for the strings, realloc'd arrays for the members),
 * printf prints it indented, strtod reads the numbers, qsort sorts them
 * for the median, and the maths library (sqrt, pow, exp, log) makes the
 * report. On NEos the C library comes with it (part 6 of the pipeline:
 * musl's string, stdio and stdlib, picolibc's malloc, translated into the
 * module), pow/exp/log from libm.nb, and printf's lines go to the
 * terminal.
 *
 * In NEos (the module's functions are <module>_<C name>):
 *   jsonfmt_pretty(text)   print the JSON indented; the number of values
 *   jsonfmt_report(text)   count, sum, mean, median, standard deviation,
 *                          geometric mean and range of its numbers
 *   jsonfmt_example(n)     both, on built-in example n (0-2)
 *
 * Strings may use 'single quotes' as well (easier to type in NEos's
 * terminal); everything else is JSON. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>

enum kind { J_NULL, J_FALSE, J_TRUE, J_NUM, J_STR, J_ARR, J_OBJ };

struct node {
    enum kind kind;
    double num;
    char *str;                 /* J_STR: the text */
    char *key;                 /* a member of an object: its key */
    struct node **kids;
    int n, cap;
};

static const char *p;          /* where the parser is */
static const char *err;        /* the first error, or 0 */
static int values;             /* values made */

static void fail(const char *why) { if (!err) err = why; }
static void skip(void) { while (*p && isspace((unsigned char)*p)) p++; }

static struct node *make(enum kind k)
{
    struct node *e = calloc(1, sizeof *e);
    if (!e) { fail("out of memory"); return 0; }
    e->kind = k;
    values++;
    return e;
}
static void add(struct node *to, struct node *kid)
{
    if (to->n == to->cap) {
        int cap = to->cap ? to->cap * 2 : 4;
        struct node **k = realloc(to->kids, cap * sizeof *k);
        if (!k) { fail("out of memory"); return; }
        to->kids = k;
        to->cap = cap;
    }
    to->kids[to->n++] = kid;
}
static void drop(struct node *e)
{
    if (!e) return;
    for (int i = 0; i < e->n; i++) drop(e->kids[i]);
    free(e->kids);
    free(e->str);
    free(e->key);
    free(e);
}

/* a string in "double" or 'single' quotes, with JSON's escapes (\uXXXX
 * written as UTF-8) */
static char *string(void)
{
    char q = *p++;
    size_t cap = 16, n = 0;
    char *s = malloc(cap);
    while (s && *p && *p != q) {
        unsigned c = (unsigned char)*p++;
        if (c == '\\') {
            c = (unsigned char)*p++;
            switch (c) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'u': {
                char hex[5] = { 0 };
                for (int i = 0; i < 4 && *p; i++) hex[i] = *p++;
                c = (unsigned)strtol(hex, 0, 16);
                break;
            }
            }
        }
        if (n + 4 >= cap) { cap *= 2; char *t = realloc(s, cap); if (!t) { free(s); s = 0; break; } s = t; }
        if (c < 0x80) s[n++] = (char)c;
        else if (c < 0x800) { s[n++] = (char)(0xC0 | c >> 6); s[n++] = (char)(0x80 | (c & 63)); }
        else { s[n++] = (char)(0xE0 | c >> 12); s[n++] = (char)(0x80 | (c >> 6 & 63)); s[n++] = (char)(0x80 | (c & 63)); }
    }
    if (!s) { fail("out of memory"); return 0; }
    if (*p != q) fail("a string without its end");
    else p++;
    s[n] = 0;
    return s;
}

static struct node *value(int depth);

static struct node *list(enum kind k, char close, int depth)
{
    struct node *e = make(k);
    p++;
    skip();
    if (*p == close) { p++; return e; }
    while (e && !err) {
        char *key = 0;
        if (k == J_OBJ) {
            skip();
            if (*p != '"' && *p != '\'') { fail("a key must be a string"); break; }
            key = string();
            skip();
            if (*p != ':') { free(key); fail("a ':' after the key"); break; }
            p++;
        }
        struct node *v = value(depth + 1);
        if (!v) { free(key); break; }
        v->key = key;
        add(e, v);
        skip();
        if (*p == ',') { p++; continue; }
        if (*p == close) { p++; break; }
        fail(k == J_ARR ? "a ',' or ']' in a list" : "a ',' or '}' in an object");
    }
    return e;
}

static struct node *value(int depth)
{
    skip();
    if (depth > 64) { fail("nested too deep"); return 0; }
    if (*p == '{') return list(J_OBJ, '}', depth);
    if (*p == '[') return list(J_ARR, ']', depth);
    if (*p == '"' || *p == '\'') { struct node *e = make(J_STR); if (e) e->str = string(); return e; }
    if (!strncmp(p, "true", 4)) { p += 4; return make(J_TRUE); }
    if (!strncmp(p, "false", 5)) { p += 5; return make(J_FALSE); }
    if (!strncmp(p, "null", 4)) { p += 4; return make(J_NULL); }
    char *end;
    double d = strtod(p, &end);
    if (end == p) { fail("not a JSON value"); return 0; }
    p = end;
    struct node *e = make(J_NUM);
    if (e) e->num = d;
    return e;
}

static struct node *parse(const char *text)
{
    p = text;
    err = 0;
    values = 0;
    struct node *root = value(0);
    skip();
    if (!err && *p) fail("more text after the value");
    if (err) {
        printf("jsonfmt: %s, at character %d\n", err, (int)(p - text));
        drop(root);
        return 0;
    }
    return root;
}

/* ── printing ─────────────────────────────────────────────────────── */
static void quoted(const char *s)
{
    putchar('"');
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') printf("\\%c", *s);
        else if (*s == '\n') printf("\\n");
        else if (*s == '\t') printf("\\t");
        else if ((unsigned char)*s < ' ') printf("\\u%04x", *s);
        else putchar(*s);
    }
    putchar('"');
}
static void show(const struct node *e, int depth, const char *key, int last)
{
    printf("%*s", depth * 2, "");
    if (key) { quoted(key); printf(": "); }
    switch (e->kind) {
    case J_NULL: printf("null"); break;
    case J_TRUE: printf("true"); break;
    case J_FALSE: printf("false"); break;
    case J_NUM: printf("%.15g", e->num); break;
    case J_STR: quoted(e->str); break;
    case J_ARR:
    case J_OBJ:
        if (!e->n) { printf(e->kind == J_ARR ? "[]" : "{}"); break; }
        printf("%c\n", e->kind == J_ARR ? '[' : '{');
        for (int i = 0; i < e->n; i++)
            show(e->kids[i], depth + 1, e->kids[i]->key, i == e->n - 1);
        printf("%*s%c", depth * 2, "", e->kind == J_ARR ? ']' : '}');
        break;
    }
    printf("%s\n", last ? "" : ",");
}

int pretty(const char *text)
{
    struct node *root = parse(text);
    if (!root) return -1;
    show(root, 0, 0, 1);
    int n = values;
    drop(root);
    return n;
}

/* ── the numbers report ───────────────────────────────────────────── */
static double *nums;
static int nn, ncap;

static void collect(const struct node *e)
{
    if (e->kind == J_NUM) {
        if (nn == ncap) {
            ncap = ncap ? ncap * 2 : 8;
            nums = realloc(nums, ncap * sizeof *nums);
        }
        nums[nn++] = e->num;
    }
    for (int i = 0; i < e->n; i++) collect(e->kids[i]);
}
static int by_value(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

int report(const char *text)
{
    struct node *root = parse(text);
    if (!root) return -1;
    nn = 0;
    collect(root);
    drop(root);
    if (!nn) { printf("no numbers\n"); return 0; }
    double sum = 0, logs = 0, sq = 0;
    int positive = 1;
    for (int i = 0; i < nn; i++) {
        sum += nums[i];
        if (nums[i] > 0) logs += log(nums[i]); else positive = 0;
    }
    double mean = sum / nn;
    for (int i = 0; i < nn; i++) sq += pow(nums[i] - mean, 2.0);
    qsort(nums, nn, sizeof *nums, by_value);
    double median = nn & 1 ? nums[nn / 2] : (nums[nn / 2 - 1] + nums[nn / 2]) / 2;
    printf("%-10s %10d\n", "numbers", nn);
    printf("%-10s %10.4f\n", "sum", sum);
    printf("%-10s %10.4f\n", "mean", mean);
    printf("%-10s %10.4f\n", "median", median);
    printf("%-10s %10.4f\n", "std dev", sqrt(sq / nn));
    if (positive) printf("%-10s %10.4f\n", "geo mean", exp(logs / nn));
    else printf("%-10s %10s\n", "geo mean", "(not all > 0)");
    printf("%-10s %10g .. %g\n", "range", nums[0], nums[nn - 1]);
    return nn;
}

static const char *examples[] = {
    "{\"name\": \"NEos\", \"cores\": 4, \"board\": {\"model\": \"Pi 3B+\", \"ram_mb\": 1024, \"clock_ghz\": 1.4},"
    " \"ports\": [\"usb\", \"hdmi\", \"sd\"], \"wifi\": true, \"bluetooth\": null}",
    "{'readings': [12.5, 13.1, 12.9, 14.2, 13.7, 12.2, 15.0], 'unit': 'C', 'sensor': {'id': 7, 'ok': true}}",
    "[1, 2, 3, [4, 5, [6, 7e2, -8.5e-1]], {\"x\": 1e21, \"y\": -0.0, \"s\": \"tab\\there \\u00e9\"}]",
};

int example(int n)
{
    const char *t = examples[(unsigned)n % 3];
    int v = pretty(t);
    printf("-- report\n");
    report(t);
    return v;
}

/* the test's own inputs (not in the demo): bad JSON, edge numbers */
static const char *inputs[] = {
    "[]", "{}", "  42  ", "\"just a string\"", "[1, 2,", "{\"a\" 1}", "[1] x",
    "{'k': [true, false, null, -0, 1e-310, 1e100]}",
    "[[[[[[[[[[1]]]]]]]]]]", "{\"esc\": \"q\\\"b\\\\s\\n\\u0041\\u20ac\"}",
    "[0.1, 0.2, 0.30000000000000004, 1e15, -3]", "nul",
};
int pretty_n(int i) { return pretty(inputs[(unsigned)i % 12]); }
int report_n(int i) { return report(inputs[(unsigned)i % 12]); }
