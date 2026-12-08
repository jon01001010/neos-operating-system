/* p9: function pointers (call_indirect: NB has none) */
typedef int (*op)(int, int);
static int o_add(int a, int b) { return a + b; }
static int o_sub(int a, int b) { return a - b; }
static int o_mul(int a, int b) { return a * b; }
static op ops[3] = { o_add, o_sub, o_mul };
int apply(int k, int a, int b) { return ops[k % 3](a, b); }
