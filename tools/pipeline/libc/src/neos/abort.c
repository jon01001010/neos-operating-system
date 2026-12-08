/* NEos: abort. A module is not a process: there is nothing to end. abort
 * stops the call that is running with a trap (WebAssembly's unreachable;
 * NB: a divide by 0), which the kernel reports and survives; the module
 * stays loaded. (exit.c and assert.c do the same after a message.) */
#include <stdlib.h>

_Noreturn void abort(void)
{
	__builtin_trap();
}
