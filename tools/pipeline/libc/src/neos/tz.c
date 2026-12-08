/* NEos: the time zone. NEos's C library keeps time in UTC only (the
 * clock module keeps its own offset, clock.nb's footer `tz`): this file
 * stands in for musl's src/time/__tz.c, which reads the TZ variable and
 * the zoneinfo files (NEos has neither). localtime() is gmtime(), mktime()
 * is timegm(), the zone is "UTC", no daylight saving. musl's own
 * __secs_to_tm, __tm_to_secs, gmtime, localtime, mktime ... do the rest,
 * unchanged. */
#include "time_impl.h"

long  __timezone = 0;
int   __daylight = 0;
char *__tzname[2] = { (char *)"UTC", (char *)"UTC" };

weak_alias(__timezone, timezone);
weak_alias(__daylight, daylight);
weak_alias(__tzname, tzname);

const char __utc[] = "UTC";

void __secs_to_zone(long long t, int local, int *isdst, long *offset, long *oppoff, const char **zonename)
{
	*isdst = 0;
	*offset = 0;
	if (oppoff) *oppoff = 0;
	*zonename = __utc;
}

static void __tzset(void)
{
}

weak_alias(__tzset, tzset);

const char *__tm_to_tzname(const struct tm *tm)
{
	return __utc;
}
