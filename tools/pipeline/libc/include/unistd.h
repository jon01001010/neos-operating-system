/* NEos: of <unistd.h>, only sbrk (src/neos/sbrk.c), which malloc uses. */
#ifndef _UNISTD_H
#define _UNISTD_H
#include <stdint.h>
void *sbrk(intptr_t);
#endif
