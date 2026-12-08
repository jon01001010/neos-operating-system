/* NEos: what assert() calls when its condition is false (musl's
 * <assert.h>): the message on the terminal, then the call that is
 * running stops with a trap (see abort.c). */
#include <stdio.h>

_Noreturn void __assert_fail(const char *expr, const char *file, int line, const char *func)
{
	fflush(stdout);
	printf("Assertion failed: %s (%s: %s: %d)\n", expr, file, func, line);
	__builtin_trap();
}
