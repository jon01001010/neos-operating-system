/* NEos: picolibc's malloc locks with __LIBC_LOCK; a NEos module is one
 * thread, so there is nothing to lock. */
#ifndef _SYS_LOCK_H
#define _SYS_LOCK_H
#define __LIBC_LOCK()
#define __LIBC_UNLOCK()
#endif
