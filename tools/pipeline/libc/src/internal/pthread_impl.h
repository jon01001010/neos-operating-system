/* NEos: one thread. musl's pthread_impl.h is the whole thread machinery;
 * the pieces of the C library NEos uses (putc.h's lock check) need only
 * "which thread am I" and "wake the waiters": here one fixed thread and
 * nobody to wake. */
#ifndef _PTHREAD_IMPL_H
#define _PTHREAD_IMPL_H

#include "atomic.h"

struct pthread {
	int tid;
};

static inline struct pthread *__pthread_self(void)
{
	static struct pthread self;
	return &self;
}

static inline void __wake(volatile void *addr, int cnt, int priv)
{
}

#endif
