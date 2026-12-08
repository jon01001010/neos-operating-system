/* p37 (and modules/demo/exprcalc.nb): a small calculator in the way of
 * real interpreters: a Pratt parser (each token's parse functions and
 * precedence in a table of function pointers, as clox in "Crafting
 * Interpreters"), compiling to bytecode for a small machine whose
 * instructions are a table of handler functions, and named functions
 * (abs min max gcd sqrt pow) in a table of their own.
 *
 *   calc("x = 7; y = x * (x + 1) / 2; y % 10")     -> 8
 *   calc("max(3, 9) ** 2 - gcd(84, 36)")           -> 69
 *   calc("a = 5; a > 3 && a < 10 ? a * 100 : -1")  -> 500
 *
 * Whole numbers (int, wrapping), variables a to z (kept between calls),
 * + - * / % ** (power), == != < <= > >=, && || ! (short-circuit), ?:,
 * unary -, parentheses, `;` between statements (the value is the last
 * one's). calc_error() says what went wrong (0: nothing), calc_code_size()
 * how long the last bytecode was. */

/* ── the tokens ── */
enum { T_NUM, T_NAME, T_PLUS, T_MINUS, T_STAR, T_SLASH, T_PCT, T_POW, T_LP, T_RP, T_COMMA, T_SEMI,
       T_EQ, T_EQEQ, T_NE, T_LT, T_LE, T_GT, T_GE, T_AND, T_OR, T_NOT, T_Q, T_COLON, T_END, T_BAD, T_COUNT };
static const char *src;
static int tok, tok_val, tok_name, err;
static int is_digit(int c) { return c >= '0' && c <= '9'; }
static int is_alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static void next(void) {
    while (*src == ' ' || *src == '\t' || *src == '\n') src++;
    char c = *src;
    if (!c) { tok = T_END; return; }
    if (is_digit(c)) { tok_val = 0; while (is_digit(*src)) tok_val = tok_val * 10 + (*src++ - '0'); tok = T_NUM; return; }
    if (is_alpha(c)) {
        const char *s = src; int h = 0;
        while (is_alpha(*src) || is_digit(*src)) h = h * 31 + *src++;
        tok = T_NAME; tok_name = (src - s == 1) ? (s[0] | 32) - 'a' : 100 + (h & 0x7fffffff) % 1000003;
        return;
    }
    src++;
    switch (c) {
    case '+': tok = T_PLUS; return;
    case '-': tok = T_MINUS; return;
    case '*': if (*src == '*') { src++; tok = T_POW; } else tok = T_STAR; return;
    case '/': tok = T_SLASH; return;
    case '%': tok = T_PCT; return;
    case '(': tok = T_LP; return;
    case ')': tok = T_RP; return;
    case ',': tok = T_COMMA; return;
    case ';': tok = T_SEMI; return;
    case '?': tok = T_Q; return;
    case ':': tok = T_COLON; return;
    case '=': if (*src == '=') { src++; tok = T_EQEQ; } else tok = T_EQ; return;
    case '!': if (*src == '=') { src++; tok = T_NE; } else tok = T_NOT; return;
    case '<': if (*src == '=') { src++; tok = T_LE; } else tok = T_LT; return;
    case '>': if (*src == '=') { src++; tok = T_GE; } else tok = T_GT; return;
    case '&': if (*src == '&') { src++; tok = T_AND; return; } break;
    case '|': if (*src == '|') { src++; tok = T_OR; return; } break;
    }
    tok = T_BAD;
}

/* ── the bytecode ── */
enum { OP_NUM, OP_GET, OP_SET, OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_POW, OP_NEG, OP_NOT,
       OP_EQ, OP_NE, OP_LT, OP_LE, OP_GT, OP_GE, OP_JZ, OP_JNZ, OP_JMP, OP_DROP, OP_CALL, OP_COUNT };
static int code[512], ncode;
static void emit(int x) { if (ncode < 512) code[ncode++] = x; else err = 5; }

/* ── the named functions: a table of pointers ── */
static int f_abs(const int *a) { return a[0] < 0 ? -a[0] : a[0]; }
static int f_min(const int *a) { return a[0] < a[1] ? a[0] : a[1]; }
static int f_max(const int *a) { return a[0] > a[1] ? a[0] : a[1]; }
static int f_gcd(const int *a) { int x = f_abs(a), y = a[1] < 0 ? -a[1] : a[1]; while (y) { int t = x % y; x = y; y = t; } return x; }
static int f_sqrt(const int *a) { if (a[0] <= 0) return 0; int r = 0; while ((r + 1) <= a[0] / (r + 1)) r++; return r; }
static int ipow(int b, int e) { int r = 1; if (e < 0) return 0; while (e) { if (e & 1) r *= b; b *= b; e >>= 1; } return r; }
static int f_pow(const int *a) { return ipow(a[0], a[1]); }
static const struct { const char *name; int (*fn)(const int *); int nargs; } FUNCS[] = {
    { "abs", f_abs, 1 }, { "min", f_min, 2 }, { "max", f_max, 2 }, { "gcd", f_gcd, 2 }, { "sqrt", f_sqrt, 1 }, { "pow", f_pow, 2 },
};
enum { NFUNCS = sizeof FUNCS / sizeof FUNCS[0] };
static int name_hash(const char *s) { int h = 0; while (*s) h = h * 31 + *s++; return 100 + (h & 0x7fffffff) % 1000003; }

/* ── the parser: a rule per token, function pointers ── */
enum { P_NONE, P_ASSIGN, P_COND, P_OR, P_AND, P_EQ, P_CMP, P_TERM, P_FACTOR, P_POW, P_UNARY };
typedef void (*parse_fn)(void);
typedef struct { parse_fn prefix, infix; int prec; } rule;
static void expr(int prec);
static void p_number(void) { emit(OP_NUM); emit(tok_val); next(); }
static void p_group(void) { next(); expr(P_ASSIGN); if (tok != T_RP) err = 2; else next(); }
static void p_unary(void) { int t = tok; next(); expr(P_UNARY); emit(t == T_MINUS ? OP_NEG : OP_NOT); }
static void p_name(void) {
    int n = tok_name; next();
    if (tok == T_EQ) { next(); expr(P_ASSIGN); if (n >= 26) { err = 3; return; } emit(OP_SET); emit(n); return; }
    if (tok == T_LP) {
        int f = -1, k = 0;
        for (int i = 0; i < NFUNCS; i++) if (name_hash(FUNCS[i].name) == n) f = i;
        if (f < 0) { err = 4; return; }
        next();
        if (tok != T_RP) for (;;) { expr(P_ASSIGN); k++; if (tok != T_COMMA) break; next(); }
        if (tok != T_RP) { err = 2; return; }
        next();
        if (k != FUNCS[f].nargs) { err = 6; return; }
        emit(OP_CALL); emit(f); return;
    }
    if (n >= 26) { err = 3; return; }
    emit(OP_GET); emit(n);
}
static int op_of(int t) {
    switch (t) {
    case T_PLUS: return OP_ADD; case T_MINUS: return OP_SUB; case T_STAR: return OP_MUL; case T_SLASH: return OP_DIV;
    case T_PCT: return OP_MOD; case T_POW: return OP_POW; case T_EQEQ: return OP_EQ; case T_NE: return OP_NE;
    case T_LT: return OP_LT; case T_LE: return OP_LE; case T_GT: return OP_GT; default: return OP_GE;
    }
}
static const rule *rule_of(int t);
static void p_binary(void) {
    int t = tok; next();
    int p = rule_of(t)->prec;
    expr(t == T_POW ? p : p + 1);          /* ** groups to the right */
    emit(op_of(t));
}
static void p_and(void) { next(); emit(OP_JZ); int j = ncode; emit(0); emit(OP_DROP); expr(P_AND + 1); code[j] = ncode; }
static void p_or(void) { next(); emit(OP_JNZ); int j = ncode; emit(0); emit(OP_DROP); expr(P_OR + 1); code[j] = ncode; }
static void p_cond(void) {
    next(); emit(OP_JZ); int j1 = ncode; emit(0); emit(OP_DROP); expr(P_ASSIGN);
    if (tok != T_COLON) { err = 2; return; }
    next(); emit(OP_JMP); int j2 = ncode; emit(0); code[j1] = ncode; emit(OP_DROP); expr(P_COND); code[j2] = ncode;
}
static const rule RULES[T_COUNT] = {
    [T_NUM] = { p_number, 0, P_NONE }, [T_NAME] = { p_name, 0, P_NONE }, [T_LP] = { p_group, 0, P_NONE },
    [T_MINUS] = { p_unary, p_binary, P_TERM }, [T_NOT] = { p_unary, 0, P_NONE }, [T_PLUS] = { 0, p_binary, P_TERM },
    [T_STAR] = { 0, p_binary, P_FACTOR }, [T_SLASH] = { 0, p_binary, P_FACTOR }, [T_PCT] = { 0, p_binary, P_FACTOR },
    [T_POW] = { 0, p_binary, P_POW }, [T_EQEQ] = { 0, p_binary, P_EQ }, [T_NE] = { 0, p_binary, P_EQ },
    [T_LT] = { 0, p_binary, P_CMP }, [T_LE] = { 0, p_binary, P_CMP }, [T_GT] = { 0, p_binary, P_CMP },
    [T_GE] = { 0, p_binary, P_CMP }, [T_AND] = { 0, p_and, P_AND }, [T_OR] = { 0, p_or, P_OR }, [T_Q] = { 0, p_cond, P_COND },
};
static const rule *rule_of(int t) { return &RULES[t]; }
static void expr(int prec) {
    parse_fn pre = rule_of(tok)->prefix;
    if (!pre) { err = 1; return; }
    pre();
    while (!err && prec <= rule_of(tok)->prec) rule_of(tok)->infix();
}

/* ── the machine: one handler function an instruction ── */
static int stack[64], sp, pc, vars[26];
static int push(int v) { if (sp >= 64) { err = 7; return 0; } stack[sp++] = v; return 1; }
static int pop(void) { return sp > 0 ? stack[--sp] : 0; }
static void x_num(void) { push(code[pc++]); }
static void x_get(void) { push(vars[code[pc++]]); }
static void x_set(void) { int v = pop(); vars[code[pc++]] = v; push(v); }
static void x_add(void) { int b = pop(), a = pop(); push((int)((unsigned)a + (unsigned)b)); }
static void x_sub(void) { int b = pop(), a = pop(); push((int)((unsigned)a - (unsigned)b)); }
static void x_mul(void) { int b = pop(), a = pop(); push((int)((unsigned)a * (unsigned)b)); }
static void x_div(void) { int b = pop(), a = pop(); if (!b || (a == -2147483647 - 1 && b == -1)) { err = 8; push(0); } else push(a / b); }
static void x_mod(void) { int b = pop(), a = pop(); if (!b || b == -1) { if (!b) err = 8; push(0); } else push(a % b); }
static void x_pow(void) { int b = pop(), a = pop(); push(ipow(a, b)); }
static void x_neg(void) { push((int)(0u - (unsigned)pop())); }
static void x_not(void) { push(!pop()); }
static void x_eq(void) { int b = pop(), a = pop(); push(a == b); }
static void x_ne(void) { int b = pop(), a = pop(); push(a != b); }
static void x_lt(void) { int b = pop(), a = pop(); push(a < b); }
static void x_le(void) { int b = pop(), a = pop(); push(a <= b); }
static void x_gt(void) { int b = pop(), a = pop(); push(a > b); }
static void x_ge(void) { int b = pop(), a = pop(); push(a >= b); }
static void x_jz(void) { int t = code[pc++]; if (!stack[sp - 1]) pc = t; }
static void x_jnz(void) { int t = code[pc++]; if (stack[sp - 1]) pc = t; }
static void x_jmp(void) { pc = code[pc]; }
static void x_drop(void) { pop(); }
static void x_call(void) {
    int f = code[pc++], n = FUNCS[f].nargs, a[2] = { 0, 0 };
    for (int i = n - 1; i >= 0; i--) a[i] = pop();
    push(FUNCS[f].fn(a));
}
static void (*const EXEC[OP_COUNT])(void) = {
    x_num, x_get, x_set, x_add, x_sub, x_mul, x_div, x_mod, x_pow, x_neg, x_not,
    x_eq, x_ne, x_lt, x_le, x_gt, x_ge, x_jz, x_jnz, x_jmp, x_drop, x_call,
};

int calc(const char *text) {
    src = text; err = 0; ncode = 0;
    next();
    for (;;) {
        expr(P_ASSIGN);
        if (err) return 0;
        if (tok == T_END) break;
        if (tok != T_SEMI) { err = 2; return 0; }
        next();
        if (tok == T_END) break;
        emit(OP_DROP);
    }
    sp = 0; pc = 0;
    while (pc < ncode && !err) EXEC[code[pc++]]();
    return sp ? stack[sp - 1] : 0;
}
int calc_error(void) { return err; }
int calc_code_size(void) { return ncode; }
int calc_var(int k) { return vars[(unsigned)k % 26]; }

/* the examples, by number (for the tests: their calls take numbers) */
static const char *const EXAMPLES[] = {
    "1 + 2 * 3", "(1 + 2) * 3", "2 ** 3 ** 2", "-7 / 2", "-7 % 3", "x = 7; y = x * (x + 1) / 2; y % 10",
    "max(3, 9) ** 2 - gcd(84, 36)", "a = 5; a > 3 && a < 10 ? a * 100 : -1", "a = 0; a || 42", "!0 + !5 + (3 != 4)",
    "sqrt(1000000) + abs(-12) + min(4, -4)", "pow(2, 30) * 2", "n = 10; f = 1; f = f * n; n = n - 1; f * n",
    "1 / 0", "3 +", "foo(1)", "max(1)", "(1 + 2", "b = 2147483647; b + 1", "1 < 2 == 1",
    "q = 3; q ? q * q : 99", "0 ? 1 : 0 ? 2 : 3", "sqrt(2147483647)", "gcd(-48, 18) + pow(-3, 3)",
};
enum { NEX = sizeof EXAMPLES / sizeof EXAMPLES[0] };
int example(int k) { return calc(EXAMPLES[(unsigned)k % NEX]); }
int example_error(int k) { calc(EXAMPLES[(unsigned)k % NEX]); return err * 1000 + ncode; }
