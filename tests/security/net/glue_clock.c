/* glue_clock.c: the test clock; a strong pi_timer_us over neos_net.c's weak one */
#include <stdint.h>
uint64_t g_us = 1000000;
uint64_t pi_timer_us(void) { return g_us; }
