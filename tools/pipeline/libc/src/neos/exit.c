/* NEos: exit. A module is not a process: there is nothing to exit to.
 * stdout is flushed, the terminal told, and the call that is running
 * stops with a trap, which the kernel reports and survives; the module
 * stays loaded. */
#include <stdio.h>
#include <stdlib.h>

_Noreturn void exit(int code)
{
	fflush(stdout);
	printf("exit(%d): the call stops here\n", code);
	__builtin_trap();
}
