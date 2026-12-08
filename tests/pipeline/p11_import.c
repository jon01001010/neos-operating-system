/* p11: a function the module imports (wasm import -> NB extern line) */
extern int host_twice(int x);
int use_host(int a) { return host_twice(a) + host_twice(a + 1); }
/* bit counting and rotation: i32 ops NB has no opcode for */
int bits(unsigned x) { return __builtin_popcount(x) * 100 + __builtin_clz(x | 1) ; }
int tz(unsigned x) { return x ? __builtin_ctz(x) : 32; }
unsigned rot(unsigned x, int k) { return (x << (k & 31)) | (x >> ((32 - k) & 31)); }
int sext(int x) { return (signed char)x + (short)(x >> 8); }
/* a pointer to the imported function: the table holds it like any other,
 * the dispatch function calls it by name (through the kernel in NEos) */
static int plus1(int x) { return x + 1; }
static int (*const hops[2])(int) = { host_twice, plus1 };
int via_ptr(int k, int x) { return hops[k & 1](x); }
/* a function pointer handed TO another module cannot work (it is a slot
 * in this module's table): refused, the function a stub that traps, the
 * header says why (so this program's translation says "not translated") */
extern int host_apply(int (*f)(int), int x);
int give_cb(int x) { return host_apply(plus1, x); }
