/* nb_native.h — compile a linked NB program to AArch64 machine code.
 *
 * After nb_program_link, nb_program_compile_native translates every
 * function of the program into native code. Calls into the program
 * (nb_interp_call) then run that code instead of interpreting the
 * bytecode; the results, traps, trap messages, instruction counts and
 * host calls are the interpreter's. A function the compiler cannot
 * translate stays interpreted (native and interpreted functions call
 * each other freely).
 *
 * Only on AArch64; elsewhere (and with -DNEOS_NO_NATIVE) compiling does
 * nothing and returns -1, and everything is interpreted.
 */
#ifndef NB_NATIVE_H
#define NB_NATIVE_H

#include "nb_interp.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int    n_funcs;       /* functions in the program */
    int    n_native;      /* ...of them compiled */
    size_t code_bytes;    /* native code size */
    char   reason[96];    /* why not (all or the first function left out) */
} nb_native_info;

/* Compile p's functions. Returns the number compiled, or -1 when native
 * code is unavailable (not AArch64, NEOS_NO_NATIVE, out of memory, ...).
 * info (may be NULL) says what happened. Compiling again replaces the
 * code. */
int  nb_program_compile_native(nb_program* p, nb_native_info* info);

/* Drop the native code: every function is interpreted again. */
void nb_program_drop_native(nb_program* p);

/* Number of functions running natively (0 when none). */
int  nb_program_native_count(const nb_program* p);

#ifdef __cplusplus
}
#endif
#endif
