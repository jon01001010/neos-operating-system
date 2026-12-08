/* p28: C's maths on doubles that clang writes as WebAssembly
 * instructions (sqrt fabs floor ceil trunc rint nearbyint copysign) or
 * calls by name (round fmod fmin fmax: the translator answers them),
 * and comparisons, with NaN and -0 */
double sqrt(double); double fabs(double); double floor(double); double ceil(double);
double trunc(double); double rint(double); double nearbyint(double); double round(double);
double copysign(double, double); double fmod(double, double); double fmin(double, double);
double fmax(double, double);
double d_sqrt(double x) { return sqrt(x); }
double d_fabs(double x) { return fabs(x); }
double d_floor(double x) { return floor(x); }
double d_ceil(double x) { return ceil(x); }
double d_trunc(double x) { return trunc(x); }
double d_rint(double x) { return rint(x); }
double d_nearbyint(double x) { return nearbyint(x); }
double d_round(double x) { return round(x); }
double d_copysign(double x, double y) { return copysign(x, y); }
double d_fmod(double x, double y) { return fmod(x, y); }
double d_fmin(double x, double y) { return fmin(x, y); }
double d_fmax(double x, double y) { return fmax(x, y); }
/* the six comparisons, each a bit, and two ways of asking for NaN */
int cmp_bits(double a, double b) {
    return (a == b) | (a != b) << 1 | (a < b) << 2 | (a > b) << 3 | (a <= b) << 4 | (a >= b) << 5 |
           (a != a) << 6 | __builtin_isunordered(a, b) << 7;
}
int cmp3(double a, double b) { return (a > b) - (a < b); }
double maxd(double a, double b) { return a > b ? a : b; }
double clamp(double x, double lo, double hi) { return x < lo ? lo : x > hi ? hi : x; }
/* is x a whole number? (floor and compare) */
int is_whole(double x) { return x == floor(x); }
/* the sign bit of -0 survives copysign and negation */
int signbit_of(double x) { return copysign(1.0, x) < 0; }
