/* p31: small programs on doubles: a square root by Newton's method, the
 * mean and variance of a table, points in a struct with double fields,
 * C function pointers taking and giving doubles, a double written as
 * decimal text by C (fixed point, 6 places), float <-> double. The
 * *_milli functions give whole numbers, for calling from NEos's terminal
 * (call dstats_sqrt_milli 2 -> 1414). */
typedef long long i64;

/* Newton's method from x (or 1), until it stops moving */
double newton_sqrt(double x) {
    if (!(x > 0)) return 0;
    double g = x > 1 ? x : 1;
    for (int i = 0; i < 100; i++) {
        double n = 0.5 * (g + x / g);
        if (n >= g) break;
        g = n;
    }
    return g;
}

static const double samples[10] = { 2.5, -1.25, 3.75, 10.0, 0.1, 7.5, -3.0, 4.0, 1e-3, 6.25 };
double mean(int n) {
    if (n > 10) n = 10;
    double s = 0;
    for (int i = 0; i < n; i++) s += samples[i];
    return n ? s / n : 0;
}
/* two passes: the mean, then the squares of the differences */
double variance(int n) {
    if (n > 10) n = 10;
    if (n < 2) return 0;
    double m = mean(n), s = 0;
    for (int i = 0; i < n; i++) { double d = samples[i] - m; s += d * d; }
    return s / (n - 1);
}
double stddev(int n) { return newton_sqrt(variance(n)); }

struct pt { double x, y; int tag; };
static struct pt pts[4] = { { 1.5, -2.0, 1 }, { 0.25, 4.0, 2 }, { -3.0, 0.5, 3 }, { 2.0, 2.0, 4 } };
double dist(int i, int j) {
    double dx = pts[i & 3].x - pts[j & 3].x, dy = pts[i & 3].y - pts[j & 3].y;
    return newton_sqrt(dx * dx + dy * dy);
}
double move_x(int i, double dx) { pts[i & 3].x += dx; return pts[i & 3].x; }
/* the polygon's area (shoelace) */
double area(void) {
    double a = 0;
    for (int i = 0; i < 4; i++) { struct pt* p = &pts[i]; struct pt* q = &pts[(i + 1) & 3]; a += p->x * q->y - q->x * p->y; }
    return (a < 0 ? -a : a) / 2;
}

typedef double (*dfn)(double);
static double twice(double x) { return 2 * x; }
static double square(double x) { return x * x; }
static double half_plus_one(double x) { return x / 2 + 1; }
static dfn table[4] = { twice, square, half_plus_one, newton_sqrt };
double apply(int k, double x) { return table[k & 3](x); }
double compose(int a, int b, double x) { return table[a & 3](table[b & 3](x)); }
/* the integral of f over [a, b] by Simpson's rule, n steps */
double simpson(int k, double a, double b) {
    dfn f = table[k & 3];
    int n = 64;
    double h = (b - a) / n, s = f(a) + f(b);
    for (int i = 1; i < n; i++) s += f(a + i * h) * (i & 1 ? 4 : 2);
    return s * h / 3;
}

/* x as text, fixed point, 6 places: "-12.345600" (|x| < 1e15) */
static char text[40];
int fmt6(double x) {
    char* p = text;
    if (x != x) { text[0] = 'n'; text[1] = 'a'; text[2] = 'n'; text[3] = 0; return 3; }
    if (x < 0) { *p++ = '-'; x = -x; }
    i64 ip = (i64)x;
    i64 fr = (i64)((x - (double)ip) * 1e6 + 0.5);
    if (fr >= 1000000) { ip++; fr -= 1000000; }
    char d[24]; int n = 0;
    do { d[n++] = (char)('0' + ip % 10); ip /= 10; } while (ip);
    while (n) *p++ = d[--n];
    *p++ = '.';
    for (int i = 5; i >= 0; i--) { p[i] = (char)('0' + fr % 10); fr /= 10; }
    p += 6;
    *p = 0;
    return (int)(p - text);
}
/* a number made from the text, to compare: each character's code, mixed */
int fmt6_hash(double x) { int n = fmt6(x); unsigned h = 2166136261u; for (int i = 0; i < n; i++) h = (h ^ (unsigned char)text[i]) * 16777619u; return (int)h; }

/* float and double together */
float lerp_f(float a, float b, double t) { return (float)(a + (b - a) * t); }
double sum_floats(int n) { double s = 0; float f = 0.1f; for (int i = 0; i < n; i++) { s += f; f *= 1.25f; } return s; }

/* whole numbers in, whole numbers out: for the terminal */
int sqrt_milli(int x) { return (int)(newton_sqrt(x) * 1000 + 0.5); }
int mean_milli(int n) { double m = mean(n) * 1000; return (int)(m < 0 ? m - 0.5 : m + 0.5); }
int stddev_milli(int n) { return (int)(stddev(n) * 1000 + 0.5); }
int area_milli(void) { return (int)(area() * 1000 + 0.5); }
int simpson_milli(int k, int a, int b) { double v = simpson(k, a, b) * 1000; return (int)(v < 0 ? v - 0.5 : v + 0.5); }
