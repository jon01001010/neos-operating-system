/* NEos: musl 1.2.5's src/stdlib/strtod.c, with `long double` as `double` (LDBL_* as DBL_*,
 * frexpl/fmodl/... as frexp/fmod/...). wasm32's long double is IEEE binary128,
 * which the translation has no maths for; musl's code is written for any
 * long double, and on machines where long double is double (arm, mips) it
 * runs as here. strtod reads a double.
 * strtold is left out (its prototype says long double) */
#include <stdlib.h>
#include "shgetc.h"
#include "floatscan.h"
#include "stdio_impl.h"

static double strtox(const char *s, char **p, int prec)
{
	FILE f;
	sh_fromstring(&f, s);
	shlim(&f, 0);
	double y = __floatscan(&f, prec, 1);
	off_t cnt = shcnt(&f);
	if (p) *p = cnt ? (char *)s + cnt : (char *)s;
	return y;
}

float strtof(const char *restrict s, char **restrict p)
{
	return strtox(s, p, 0);
}

double strtod(const char *restrict s, char **restrict p)
{
	return strtox(s, p, 1);
}
