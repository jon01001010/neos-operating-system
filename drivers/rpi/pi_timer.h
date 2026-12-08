/* pi_timer.h — Pi 3B system timer.
 *
 * pi_timer_us() returns a free-running microsecond count.
 * Backed by BCM2837 system timer on real hardware, ARM generic
 * timer (CNTPCT_EL0) under QEMU. Code using this gets the
 * same units in both environments.
 */
#ifndef PI_TIMER_H
#define PI_TIMER_H

#include <stdint.h>

uint64_t pi_timer_us(void);              /* current time, microseconds */
void     pi_timer_wait_us(uint32_t us);  /* busy-wait */
void     pi_timer_wait_ms(uint32_t ms);
int      pi_timer_source(void);          /* 1=sysT, 0=generic timer */

#endif
