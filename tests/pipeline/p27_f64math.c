/* p27: doubles: + - * /, negation, a polynomial (Horner), sums and
 * products in loops, doubles mixed with int, unsigned and float */
double add(double a, double b) { return a + b; }
double sub(double a, double b) { return a - b; }
double mul(double a, double b) { return a * b; }
double dvd(double a, double b) { return a / b; }
double neg(double a) { return -a; }
double absd(double a) { return a < 0 ? -a : a; }
/* 3.5 x^4 - 2.25 x^3 + 0.125 x^2 - 7 x + 0.001 */
double horner(double x) { return (((3.5 * x - 2.25) * x + 0.125) * x - 7.0) * x + 1e-3; }
/* 1 + 1/2 + ... + 1/n */
double harmonic(int n) { double s = 0; for (int i = 1; i <= n; i++) s += 1.0 / i; return s; }
/* (1 + 1/1^2)(1 + 1/2^2)...(1 + 1/n^2) */
double prod(int n) { double p = 1; for (int i = 1; i <= n; i++) p *= 1.0 + 1.0 / ((double)i * i); return p; }
/* Kahan's compensated sum of 0.1, n times */
double kahan(int n) {
    double s = 0, c = 0;
    for (int i = 0; i < n; i++) { double y = 0.1 - c; double t = s + y; c = (t - s) - y; s = t; }
    return s;
}
double mixed(int a, unsigned b, float c) { return a * 0.5 + b / 3.0 + c; }
/* x^n by squaring (n >= 0) */
double powi(double x, int n) { double r = 1; while (n) { if (n & 1) r *= x; x *= x; n >>= 1; } return r; }
/* a double kept between calls */
static double acc;
double accumulate(double x) { acc = acc * 0.5 + x; return acc; }
int sign_of(double x) { return x > 0 ? 1 : x < 0 ? -1 : 0; }
