/* NEos: one locale, C with UTF-8 text (NEos's text is UTF-8). musl's
 * locale_impl.h keeps the locale per thread; here it is fixed. */
#ifndef _LOCALE_IMPL_H
#define _LOCALE_IMPL_H

#include <stdlib.h>

#define CURRENT_UTF8 1

#undef MB_CUR_MAX
#define MB_CUR_MAX 4

/* (part 8) messages are not translated: musl's strerror gives its own C
 * locale text */
#define CURRENT_LOCALE ((locale_t)0)
#define LCTRANS(msg, lc, loc) (msg)
#define LCTRANS_CUR(msg) (msg)

#endif
