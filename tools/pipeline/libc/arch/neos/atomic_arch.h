/* NEos: atomic_arch.h, the part of musl's atomics a port writes (musl's
 * src/internal/atomic.h builds the rest on a_cas). A NEos module runs on
 * one core at a time and does not interrupt itself, so "atomic" is plain
 * C here. The bit counts are the compiler's builtins, which the
 * translation writes as NB (__nb_ctz, __nb_clz). */
#define a_cas a_cas
static inline int a_cas(volatile int *p, int t, int s)
{
	int old = *p;
	if (old == t) *p = s;
	return old;
}

#define a_ctz_32 a_ctz_32
static inline int a_ctz_32(uint32_t x)
{
	return __builtin_ctz(x);
}

#define a_clz_32 a_clz_32
static inline int a_clz_32(uint32_t x)
{
	return __builtin_clz(x);
}

#define a_barrier a_barrier
static inline void a_barrier(void)
{
}
