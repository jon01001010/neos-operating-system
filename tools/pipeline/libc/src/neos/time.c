/* NEos: the time of day, for C's time() (and Date in JavaScript, part 8).
 * This file stands in for musl's src/time/time.c and the clock_gettime
 * system call under it. NEos knows the time only where a module or port
 * provides host_time_unix() (the watch: from a time server once its wifi
 * has an address; clock.nb asks the same way): seconds since 1970 UTC, 0
 * until known. Where nobody provides it (the Pi today), time() is 0:
 * 1 January 1970, as a computer without a clock would say. Asked through
 * host_providers first, so a missing provider is not called. */
#include <time.h>

int host_providers(const char *name);
int host_time_unix(void);

time_t time(time_t *t)
{
	time_t now = 0;
	if (host_providers("host_time_unix") == 1)
		now = (unsigned)host_time_unix();
	if (t) *t = now;
	return now;
}
