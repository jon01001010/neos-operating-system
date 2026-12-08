/* NEos: sbrk, the memory malloc (picolibc's nano-malloc) asks for.
 *
 * A translated module's memory (tools/pipeline/NEOS-STATUS.md, part 2's
 * "Memory"): the C stack from 0, the C's data, then the heap from
 * __heap_base to __heap_end (clang's pages). Above __heap_end lies the
 * page NEos adds: its top holds the bridge (callers' strings) and the
 * `string` constants, and it is never handed out. More memory comes from
 * memory.grow (NB's mem_grow), whose pages lie ABOVE that page. So the
 * heap is two regions: __heap_base .. __heap_end first, then the grown
 * pages, which follow one another. What is left of the first region when
 * the first grow comes stays unused (malloc's free list keeps what it had
 * already taken from it). */
#include <stdint.h>
#include <errno.h>

extern unsigned char __heap_base[], __heap_end[];

static unsigned char *cur, *end;

void *sbrk(intptr_t n)
{
	if (!cur) {
		cur = __heap_base;
		end = __heap_end;
	}
	if (n < 0) {
		errno = ENOMEM;
		return (void *)-1;
	}
	if ((uintptr_t)n > (uintptr_t)(end - cur)) {
		/* more pages; they start where the memory ended (the old size) */
		uintptr_t pages = ((uintptr_t)n + 65535) / 65536;
		intptr_t old = __builtin_wasm_memory_grow(0, pages);
		if (old < 0) {
			errno = ENOMEM;
			return (void *)-1;
		}
		unsigned char *at = (unsigned char *)(old * 65536);
		/* not right after this region (the first grow: the page NEos
		 * adds lies between): a new region */
		if (at != end) cur = at;
		end = at + pages * 65536;
	}
	void *p = cur;
	cur += n;
	return p;
}
