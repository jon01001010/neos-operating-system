/* p36: a small bytecode machine in C, the shape of a script engine's
 * inner loop (MuJS's jsR_run is one): the same programs run by three
 * dispatchers. (1) computed goto (GNU C: a table of label addresses,
 * `goto *op[code]`; clang turns it into one big switch over the label
 * number), (2) a switch in a loop, (3) a table of handler functions
 * (call_indirect). Stack machine: push, arithmetic, compare, jumps,
 * calls with a frame, loads/stores of locals. */
enum { PUSH, ADD, SUB, MUL, DIV, MOD, NEG, DUP, SWAP, DROP, LT, EQ, JMP, JZ, CALL, RET, LOAD, STORE, PRINT, HALT, NOPS };

typedef struct {
    int stack[64], sp;
    int frames[16], fp;
    int locals[16][4];
    int pc, out, steps;
} vm;

static int div0(int a, int b) { return b ? a / b : 0; }
static int mod0(int a, int b) { return b ? a % b : 0; }

/* (1) computed goto */
static int run_goto(vm *m, const int *code) {
    static void *const ops[NOPS] = { &&o_push, &&o_add, &&o_sub, &&o_mul, &&o_div, &&o_mod, &&o_neg, &&o_dup, &&o_swap,
        &&o_drop, &&o_lt, &&o_eq, &&o_jmp, &&o_jz, &&o_call, &&o_ret, &&o_load, &&o_store, &&o_print, &&o_halt };
    int *st = m->stack;
#define NEXT do { m->steps++; if (m->steps > 100000) return -1; goto *ops[code[m->pc++]]; } while (0)
    NEXT;
o_push:  st[m->sp++] = code[m->pc++]; NEXT;
o_add:   m->sp--; st[m->sp - 1] += st[m->sp]; NEXT;
o_sub:   m->sp--; st[m->sp - 1] -= st[m->sp]; NEXT;
o_mul:   m->sp--; st[m->sp - 1] *= st[m->sp]; NEXT;
o_div:   m->sp--; st[m->sp - 1] = div0(st[m->sp - 1], st[m->sp]); NEXT;
o_mod:   m->sp--; st[m->sp - 1] = mod0(st[m->sp - 1], st[m->sp]); NEXT;
o_neg:   st[m->sp - 1] = -st[m->sp - 1]; NEXT;
o_dup:   st[m->sp] = st[m->sp - 1]; m->sp++; NEXT;
o_swap:  { int t = st[m->sp - 1]; st[m->sp - 1] = st[m->sp - 2]; st[m->sp - 2] = t; } NEXT;
o_drop:  m->sp--; NEXT;
o_lt:    m->sp--; st[m->sp - 1] = st[m->sp - 1] < st[m->sp]; NEXT;
o_eq:    m->sp--; st[m->sp - 1] = st[m->sp - 1] == st[m->sp]; NEXT;
o_jmp:   m->pc = code[m->pc]; NEXT;
o_jz:    m->sp--; if (st[m->sp] == 0) m->pc = code[m->pc]; else m->pc++; NEXT;
o_call:  m->frames[m->fp++] = m->pc + 1; m->pc = code[m->pc]; NEXT;
o_ret:   if (m->fp == 0) return st[m->sp - 1]; m->pc = m->frames[--m->fp]; NEXT;
o_load:  st[m->sp++] = m->locals[m->fp][code[m->pc++] & 3]; NEXT;
o_store: m->locals[m->fp][code[m->pc++] & 3] = st[--m->sp]; NEXT;
o_print: m->out = m->out * 31 + st[--m->sp]; NEXT;
o_halt:  return m->sp ? st[m->sp - 1] : 0;
#undef NEXT
}

/* (2) a switch in a loop */
static int run_switch(vm *m, const int *code) {
    int *st = m->stack;
    for (;;) {
        if (++m->steps > 100000) return -1;
        switch (code[m->pc++]) {
        case PUSH:  st[m->sp++] = code[m->pc++]; break;
        case ADD:   m->sp--; st[m->sp - 1] += st[m->sp]; break;
        case SUB:   m->sp--; st[m->sp - 1] -= st[m->sp]; break;
        case MUL:   m->sp--; st[m->sp - 1] *= st[m->sp]; break;
        case DIV:   m->sp--; st[m->sp - 1] = div0(st[m->sp - 1], st[m->sp]); break;
        case MOD:   m->sp--; st[m->sp - 1] = mod0(st[m->sp - 1], st[m->sp]); break;
        case NEG:   st[m->sp - 1] = -st[m->sp - 1]; break;
        case DUP:   st[m->sp] = st[m->sp - 1]; m->sp++; break;
        case SWAP:  { int t = st[m->sp - 1]; st[m->sp - 1] = st[m->sp - 2]; st[m->sp - 2] = t; } break;
        case DROP:  m->sp--; break;
        case LT:    m->sp--; st[m->sp - 1] = st[m->sp - 1] < st[m->sp]; break;
        case EQ:    m->sp--; st[m->sp - 1] = st[m->sp - 1] == st[m->sp]; break;
        case JMP:   m->pc = code[m->pc]; break;
        case JZ:    m->sp--; if (st[m->sp] == 0) m->pc = code[m->pc]; else m->pc++; break;
        case CALL:  m->frames[m->fp++] = m->pc + 1; m->pc = code[m->pc]; break;
        case RET:   if (m->fp == 0) return st[m->sp - 1]; m->pc = m->frames[--m->fp]; break;
        case LOAD:  st[m->sp++] = m->locals[m->fp][code[m->pc++] & 3]; break;
        case STORE: m->locals[m->fp][code[m->pc++] & 3] = st[--m->sp]; break;
        case PRINT: m->out = m->out * 31 + st[--m->sp]; break;
        case HALT:  return m->sp ? st[m->sp - 1] : 0;
        default:    return -2;
        }
    }
}

/* (3) a table of handlers: each returns 0 to go on, 1 to stop */
typedef int (*handler)(vm *, const int *);
static int h_push(vm *m, const int *c) { m->stack[m->sp++] = c[m->pc++]; return 0; }
static int h_add(vm *m, const int *c) { (void)c; m->sp--; m->stack[m->sp - 1] += m->stack[m->sp]; return 0; }
static int h_sub(vm *m, const int *c) { (void)c; m->sp--; m->stack[m->sp - 1] -= m->stack[m->sp]; return 0; }
static int h_mul(vm *m, const int *c) { (void)c; m->sp--; m->stack[m->sp - 1] *= m->stack[m->sp]; return 0; }
static int h_div(vm *m, const int *c) { (void)c; m->sp--; m->stack[m->sp - 1] = div0(m->stack[m->sp - 1], m->stack[m->sp]); return 0; }
static int h_mod(vm *m, const int *c) { (void)c; m->sp--; m->stack[m->sp - 1] = mod0(m->stack[m->sp - 1], m->stack[m->sp]); return 0; }
static int h_neg(vm *m, const int *c) { (void)c; m->stack[m->sp - 1] = -m->stack[m->sp - 1]; return 0; }
static int h_dup(vm *m, const int *c) { (void)c; m->stack[m->sp] = m->stack[m->sp - 1]; m->sp++; return 0; }
static int h_swap(vm *m, const int *c) { (void)c; int t = m->stack[m->sp - 1]; m->stack[m->sp - 1] = m->stack[m->sp - 2]; m->stack[m->sp - 2] = t; return 0; }
static int h_drop(vm *m, const int *c) { (void)c; m->sp--; return 0; }
static int h_lt(vm *m, const int *c) { (void)c; m->sp--; m->stack[m->sp - 1] = m->stack[m->sp - 1] < m->stack[m->sp]; return 0; }
static int h_eq(vm *m, const int *c) { (void)c; m->sp--; m->stack[m->sp - 1] = m->stack[m->sp - 1] == m->stack[m->sp]; return 0; }
static int h_jmp(vm *m, const int *c) { m->pc = c[m->pc]; return 0; }
static int h_jz(vm *m, const int *c) { m->sp--; if (m->stack[m->sp] == 0) m->pc = c[m->pc]; else m->pc++; return 0; }
static int h_call(vm *m, const int *c) { m->frames[m->fp++] = m->pc + 1; m->pc = c[m->pc]; return 0; }
static int h_ret(vm *m, const int *c) { (void)c; if (m->fp == 0) return 1; m->pc = m->frames[--m->fp]; return 0; }
static int h_load(vm *m, const int *c) { m->stack[m->sp++] = m->locals[m->fp][c[m->pc++] & 3]; return 0; }
static int h_store(vm *m, const int *c) { m->locals[m->fp][c[m->pc++] & 3] = m->stack[--m->sp]; return 0; }
static int h_print(vm *m, const int *c) { (void)c; m->out = m->out * 31 + m->stack[--m->sp]; return 0; }
static int h_halt(vm *m, const int *c) { (void)c; if (!m->sp) m->stack[m->sp++] = 0; return 1; }
static const handler HANDLERS[NOPS] = { h_push, h_add, h_sub, h_mul, h_div, h_mod, h_neg, h_dup, h_swap, h_drop,
    h_lt, h_eq, h_jmp, h_jz, h_call, h_ret, h_load, h_store, h_print, h_halt };
static int run_table(vm *m, const int *code) {
    for (;;) {
        if (++m->steps > 100000) return -1;
        unsigned op = (unsigned)code[m->pc++];
        if (op >= NOPS) return -2;
        if (HANDLERS[op](m, code)) return m->stack[m->sp - 1];
    }
}

/* the programs */
static const int FACT[] = {          /* n! of the argument (local 0), by a loop */
    STORE, 0, PUSH, 1, STORE, 1,
    LOAD, 0, PUSH, 1, LT, JZ, 15, JMP, 31,
    LOAD, 1, LOAD, 0, MUL, STORE, 1, LOAD, 0, PUSH, 1, SUB, STORE, 0, JMP, 6,
    LOAD, 1, HALT };
static const int FIB[] = {           /* fib(n), by calls: f(n) = n < 2 ? n : f(n-1) + f(n-2) */
    CALL, 3, HALT,
    STORE, 0, LOAD, 0, PUSH, 2, LT, JZ, 15, LOAD, 0, RET,
    LOAD, 0, PUSH, 1, SUB, CALL, 3, LOAD, 0, PUSH, 2, SUB, CALL, 3, ADD, RET };
static const int GCDP[] = {          /* gcd of two arguments, printing each step */
    STORE, 1, STORE, 0,
    LOAD, 1, PUSH, 0, EQ, JZ, 14, LOAD, 0, HALT,
    LOAD, 0, PRINT, LOAD, 0, LOAD, 1, MOD, LOAD, 1, STORE, 0, STORE, 1, JMP, 4 };

static int run(int how, const int *code, int a, int b, int nargs, int *out, int *steps) {
    static vm m;
    m.sp = 0; m.fp = 0; m.pc = 0; m.out = 0; m.steps = 0;
    /* (no zeroing loop: clang would make it a call to memset, which is
     * libc, part 6; every program stores a local before it loads it) */
    m.locals[0][0] = 0; m.locals[0][1] = 0; m.locals[0][2] = 0; m.locals[0][3] = 0;
    m.stack[m.sp++] = a;
    if (nargs > 1) m.stack[m.sp++] = b;
    int r = how == 0 ? run_goto(&m, code) : how == 1 ? run_switch(&m, code) : run_table(&m, code);
    *out = m.out; *steps = m.steps;
    return r;
}
int fact(int how, int n) { int o, s; int r = run(how, FACT, n, 0, 1, &o, &s); return r; }
int fact_steps(int how, int n) { int o, s; run(how, FACT, n, 0, 1, &o, &s); return s; }
int fib(int how, int n) { int o, s; return run(how, FIB, n, 0, 1, &o, &s); }
int gcd_out(int how, int a, int b) { int o, s; int r = run(how, GCDP, a, b, 2, &o, &s); return r * 1000 + (o & 0xffff) % 1000; }
/* a program built at run time: sum 1..n, all three must agree */
static int prog[64];
int sum_prog(int how, int n) {
    int k = 0;
    prog[k++] = STORE; prog[k++] = 0; prog[k++] = PUSH; prog[k++] = 0; prog[k++] = STORE; prog[k++] = 1;
    int top = k;
    prog[k++] = LOAD; prog[k++] = 0; prog[k++] = JZ; int patch = k++;
    prog[k++] = LOAD; prog[k++] = 1; prog[k++] = LOAD; prog[k++] = 0; prog[k++] = ADD; prog[k++] = STORE; prog[k++] = 1;
    prog[k++] = LOAD; prog[k++] = 0; prog[k++] = PUSH; prog[k++] = 1; prog[k++] = SUB; prog[k++] = STORE; prog[k++] = 0;
    prog[k++] = JMP; prog[k++] = top;
    prog[patch] = k;
    prog[k++] = LOAD; prog[k++] = 1; prog[k++] = DUP; prog[k++] = PRINT; prog[k++] = HALT;
    int o, s; return run(how, prog, n, 0, 1, &o, &s);
}
int bad_op(int how) { static const int BAD[] = { PUSH, 1, 99 }; int o, s; return how == 0 ? 0 : run(how, BAD, 0, 0, 1, &o, &s); }
