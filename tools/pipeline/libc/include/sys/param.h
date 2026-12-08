/* NEos: what picolibc's malloc takes from <sys/param.h> and picolibc's
 * <sys/cdefs.h>: MIN, MAX and __align_up. */
#ifndef _SYS_PARAM_H
#define _SYS_PARAM_H
#define MIN(a,b) (((a)<(b))?(a):(b))
#define MAX(a,b) (((a)>(b))?(a):(b))
#define __align_up(x, y) __builtin_align_up(x, y)
#endif
