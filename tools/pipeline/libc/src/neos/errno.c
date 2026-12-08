/* NEos: errno, one for the module (musl keeps it per thread:
 * src/errno/__errno_location.c). */
#include <errno.h>

static int errno_val;

int *__errno_location(void)
{
	return &errno_val;
}

weak_alias(__errno_location, ___errno_location);
