/* NEos: musl 1.2.5's src/internal/floatscan.h, with `long double` as `double` (LDBL_* as DBL_*,
 * frexpl/fmodl/... as frexp/fmod/...). wasm32's long double is IEEE binary128,
 * which the translation has no maths for; musl's code is written for any
 * long double, and on machines where long double is double (arm, mips) it
 * runs as here. strtod reads a double. */
#ifndef FLOATSCAN_H
#define FLOATSCAN_H

#include <stdio.h>

hidden double __floatscan(FILE *, int, int);

#endif
