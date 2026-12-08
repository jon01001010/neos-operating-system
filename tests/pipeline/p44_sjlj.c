/* p44: setjmp/longjmp (pipeline part 8). C's way out of several
 * functions at once, as MuJS throws every JavaScript exception and Unity
 * leaves a failing test. In the translation: clang's Emscripten lowering
 * (-mllvm -enable-emscripten-sjlj, chosen by c2nb.sh when the C uses
 * setjmp), Emscripten's helpers (libc/src/emscripten/emscripten_setjmp.c)
 * and the translator's unwinding: after a call that can reach longjmp,
 * return at once while __THREW__ is set, up to the invoke_* that LLVM put
 * around the call in the function that called setjmp. Each answer is
 * compared with the same C built natively (glibc's real setjmp). */
#include <setjmp.h>

static jmp_buf top;
static int trail;                     /* the frames that ran their ends */

__attribute__((noinline)) static void deep(int n, int at)
{
    if (n == at) longjmp(top, n + 100);
    deep(n + 1, at);
    trail++;                          /* never runs when the jump passes */
}

/* longjmp through several frames: setjmp gives the value passed */
int through(int at)
{
    volatile int before = 7;
    int r;
    trail = 0;
    if ((r = setjmp(top)) != 0) return r * 1000 + before * 10 + trail;
    deep(0, at);
    return -1;
}

/* longjmp(env, 0): setjmp gives 1, as C says */
int zero(void)
{
    jmp_buf b;
    int r = setjmp(b);
    if (r) return r;
    longjmp(b, 0);
}

/* nested setjmps: the inner one catches, rethrows to the outer */
static jmp_buf outer_b, inner_b;
__attribute__((noinline)) static void boom(int v) { if (v) longjmp(inner_b, v); }
__attribute__((noinline)) static int inner(int v, int rethrow)
{
    int r = setjmp(inner_b);
    if (r) {
        if (rethrow) longjmp(outer_b, r + 1);
        return r * 2;
    }
    boom(v);
    return 5;
}
int nested(int v, int rethrow)
{
    int r = setjmp(outer_b);
    if (r) return 900 + r;
    return inner(v, rethrow);
}

/* longjmp from a function called through a pointer */
static jmp_buf fp_b;
__attribute__((noinline)) static int add1(int x) { return x + 1; }
__attribute__((noinline)) static int bail(int x) { longjmp(fp_b, x * 3); }
static int (*const ops[2])(int) = { add1, bail };
int via_pointer(int which, int x)
{
    int (*volatile f)(int) = ops[which & 1];
    int r = setjmp(fp_b);
    if (r) return -r;
    return f(x);
}

/* a loop that jumps back to its setjmp: counts kept in volatile locals,
 * as C requires for values changed after setjmp */
static jmp_buf loop_b;
__attribute__((noinline)) static void again(int i) { longjmp(loop_b, i + 1); }
int looping(int n)
{
    volatile int i = 0, sum = 0;
    int r = setjmp(loop_b);
    sum += r;
    if (i < n) { i++; again(i); }
    return sum * 100 + i;
}

/* each level of a recursion sets its own jmp_buf; a jump from the
 * bottom stops at the level it names, the levels above go on */
static jmp_buf *levels[32];
__attribute__((noinline)) static void jumpto(int level, int v) { longjmp(*levels[level], v); }
__attribute__((noinline)) static int rec(int depth, int max, int target)
{
    jmp_buf here;
    int r;
    levels[depth] = &here;
    if ((r = setjmp(here)) != 0) return r + depth * 10000;
    if (depth == max) { jumpto(target, 77); return -1; }
    return rec(depth + 1, max, target) + 1;
}
int levels_test(int max, int target) { return rec(0, max, target); }

/* no jump at all: setjmp gives 0, the code runs straight */
int nojump(int x)
{
    jmp_buf b;
    if (setjmp(b)) return -1;
    return x * 2;
}

/* longjmp after the C stack grew (arrays in the frames passed): the
 * stack pointer must be where it was at the setjmp */
static jmp_buf stk_b;
__attribute__((noinline)) static int stacky(int n)
{
    volatile char buf[200];
    int i;
    for (i = 0; i < 200; i++) buf[i] = (char)(i + n);
    if (n == 0) longjmp(stk_b, buf[5]);
    return stacky(n - 1) + buf[n];
}
__attribute__((noinline)) static int sp_probe(void)
{
    volatile char a[64];
    a[0] = 1;
    return (int)(unsigned long)&a[0] & 0xffff;
}
int stack_back(int n)
{
    int before = sp_probe(), after, r;
    if ((r = setjmp(stk_b)) != 0) {
        after = sp_probe();
        return r * 10 + (before == after);
    }
    return stacky(n);
}
