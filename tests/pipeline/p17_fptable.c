/* p17: tables of function pointers of different types, a callback */
typedef int (*binop)(int, int);
typedef int (*unop)(int);
static int b_add(int a, int b) { return a + b; }
static int b_sub(int a, int b) { return a - b; }
static int b_mul(int a, int b) { return a * b; }
static int b_min(int a, int b) { return a < b ? a : b; }
static int b_max(int a, int b) { return a > b ? a : b; }
static int u_neg(int a) { return -a; }
static int u_sq(int a) { return a * a; }
static int u_inc(int a) { return a + 1; }
static const binop bins[] = { b_add, b_sub, b_mul, b_min, b_max };
static unop uns[] = { u_neg, u_sq, u_inc };
static const struct { const char *name; binop f; } named[] = { { "add", b_add }, { "max", b_max } };
int run_bin(int k, int a, int b) { return bins[(unsigned)k % 5](a, b); }
int run_un(int k, int a) { return uns[(unsigned)k % 3](a); }
static int fold(binop f, const int *xs, int n, int acc) { for (int i = 0; i < n; i++) acc = f(acc, xs[i]); return acc; }
int fold_table(int k) {
    static const int xs[6] = { 3, -1, 4, 1, -5, 9 };
    return fold(bins[(unsigned)k % 5], xs, 6, k == 2 ? 1 : 0);
}
int by_name(int k, int a, int b) { return named[k & 1].f(a, b) + named[k & 1].name[0]; }
void set_un(int k, int which) { uns[(unsigned)k % 3] = uns[(unsigned)which % 3]; }
