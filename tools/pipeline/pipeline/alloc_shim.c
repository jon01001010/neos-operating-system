/* alloc_shim.c — pipeline-land stand-in for substrate alloc.nb
 *
 * On the real NEos substrate, alloc.nb provides mem_alloc/mem_free,
 * each module has its own memory base, and the kernel maps it. In
 * pipeline-land (qemu, this test harness) there's no kernel and no
 * per-module mapping, so we provide the same exported names backed by
 * libc malloc/free. The JS-derived module calls these by name and gets
 * a working allocator without knowing or caring about the difference.
 *
 * When the JS-derived .nb eventually runs on real NEos, the loader
 * resolves these names against the real alloc.nb instead of this shim.
 * No change to the .nb required.
 */
#include <stdlib.h>
#include <stdint.h>

int mem_init(void) { return 0; }

int mem_alloc(int sz) {
    void *p = malloc((size_t)(unsigned)sz);
    return (int)(intptr_t)p;
}

void mem_free(int addr) {
    free((void*)(intptr_t)addr);
}
