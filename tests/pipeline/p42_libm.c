/* p42: a program that calls C's maths library: pow, exp, log, sin, cos,
 * atan2, hypot, cbrt, tanh, sinf ... go to libm.nb (musl's libm,
 * translated; one shared module, called through the kernel); frexp,
 * ldexp, modf (they write through a pointer) are translated into this
 * module. Built natively with the same musl libm (tests/pipeline/run.sh),
 * so every answer is equal bit for bit. */
#include <math.h>

double power(double x, double y) { return pow(x, y); }
double expo(double x) { return exp(x) + log(x > 0 ? x : -x + 1); }
double trig(double x) { return sin(x) * cos(x) + tan(x / 3); }
double angle(double y, double x) { return atan2(y, x) + atan(y) + asin(fmod(x, 1.0)) + acos(fmod(y, 1.0)); }
double lengths(double x, double y) { return hypot(x, y) + cbrt(x * y) + sqrt(fabs(x)); }
double hyper(double x) { return sinh(x) - cosh(x / 2) + tanh(x * 3) + asinh(x) + acosh(fabs(x) + 1) + atanh(x / (fabs(x) + 1)); }
double logs(double x) { return log2(x) + log10(x) + log1p(x) + expm1(x / 100) + exp2(x / 10); }
double special(double x) { return erf(x) + erfc(x) + tgamma(x / 2 + 0.25); }
float floats(float x) { return sinf(x) + cosf(x) * expf(x / 10) + logf(fabsf(x) + 1) + powf(fabsf(x), 0.75f) + atan2f(x, 2); }

/* frexp, ldexp, modf: into the module (pointers), with libm's pow beside */
double parts(double x)
{
    int e;
    double m = frexp(x, &e);
    double ip, fp = modf(x, &ip);
    return ldexp(m, e + 1) + fp * 1000 + ip / 1000 + scalbn(1.0, e % 50) + e;
}
/* a small numerical program: the compound interest table and a Simpson's
 * rule integral of exp(-x^2) */
double interest(int years, int pct)
{
    double r = pct / 100.0, total = 0;
    for (int y = 1; y <= years; y++) total += pow(1 + r / 12, 12.0 * y);
    return total;
}
double simpson(int n)
{
    double a = -3, b = 3, h = (b - a) / n, s = exp(-a * a) + exp(-b * b);
    for (int i = 1; i < n; i++) { double x = a + i * h; s += (i & 1 ? 4 : 2) * exp(-x * x); }
    return s * h / 3;
}
