/* p45: recursion deeper than NEos's 256 NB calls (pipeline part 8,
 * c2nb.sh --flat, tools/pipeline/nb_flatcalls.js). The functions that call
 * each other in a cycle run in one NB function with their calls kept on a
 * stack in the module's memory, so C recursion is bounded by the C stack
 * given (C2NB_STACK below), not by NB's call depth. Each answer compared
 * with the same C built natively. */
// C2NB_ARGS: --flat
// C2NB_STACK: 1048576
#include <setjmp.h>

/* plain recursion, 10 000+ deep */
int depth(int n) { return n ? depth(n - 1) + 1 : 0; }

/* mutual recursion: even/odd through two functions */
int is_odd(int n);
int is_even(int n) { return n == 0 ? 1 : is_odd(n - 1); }
int is_odd(int n) { return n == 0 ? 0 : is_even(n - 1); }

/* recursion with locals live across the calls (each run keeps its own) */
int sum_sq(int n)
{
    int a = n * n, b;
    if (n == 0) return 0;
    b = sum_sq(n - 1);
    return a + b + (a & 1);
}

/* a recursive descent (expression depth) over a string: (((...1...))) */
static const char *p;
static int expr(void);
static int atom(void)
{
    if (*p == '(') { int v; p++; v = expr(); if (*p == ')') p++; return v; }
    if (*p >= '0' && *p <= '9') return *p++ - '0';
    return -1000;
}
static int expr(void)
{
    int v = atom();
    while (*p == '+') { p++; v += atom(); }
    return v;
}
static char text[20010];
int parens(int n)
{
    int i, k = 0;
    if (n > 10000) n = 10000;
    for (i = 0; i < n; i++) text[k++] = '(';
    text[k++] = '1';
    for (i = 0; i < n; i++) { text[k++] = '+'; text[k++] = '1'; text[k++] = ')'; }
    text[k] = 0;
    p = text;
    return expr();
}

/* Ackermann (a classic deep, branching recursion) */
int ack(int m, int n)
{
    if (m == 0) return n + 1;
    if (n == 0) return ack(m - 1, 1);
    return ack(m - 1, ack(m, n - 1));
}

/* a longjmp from the bottom of a deep recursion back to the top */
static jmp_buf top;
static int sink;
__attribute__((noinline)) static void down(int n)
{
    if (n == 0) longjmp(top, 7);
    down(n - 1);
    sink++;
}
int jump_out(int n)
{
    int r;
    sink = 0;
    if ((r = setjmp(top)) != 0) return r * 100000 + sink;
    down(n);
    return -1;
}

/* recursion through a function pointer */
static int (*volatile self)(int);
static int via_ptr(int n) { return n ? self(n - 1) + 2 : 0; }
int pointer_rec(int n) { self = via_ptr; return via_ptr(n); }

/* a binary tree built and walked recursively */
struct node { int v; struct node *l, *r; };
static struct node pool[4096];
static int used;
static struct node *build(int lo, int hi)
{
    struct node *t;
    int mid;
    if (lo > hi) return 0;
    mid = (lo + hi) / 2;
    t = &pool[used++];
    t->v = mid;
    t->l = build(lo, mid - 1);
    t->r = build(mid + 1, hi);
    return t;
}
static int walk(struct node *t, int d) { return t ? walk(t->l, d + 1) + walk(t->r, d + 1) + t->v * d : 0; }
int tree_sum(int n) { used = 0; if (n > 4000) n = 4000; return walk(build(1, n), 1); }
/* a degenerate (list-shaped) tree: 3000 deep */
static struct node *chain(int n) { struct node *t; if (!n) return 0; t = &pool[used++]; t->v = n; t->l = chain(n - 1); t->r = 0; return t; }
int chain_sum(int n) { used = 0; if (n > 4000) n = 4000; return walk(chain(n), 1); }
