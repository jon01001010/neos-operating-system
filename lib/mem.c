/* mem.c — memcpy, memmove and memset for the kernel.
 *
 * The C library linked into the kernel is picolibc's size-optimised
 * build, whose memcpy and memset move one byte at a time. These take
 * their place (the kernel's objects are linked before -lc): 16 bytes a
 * step when the addresses allow it, bytes for the rest.
 *
 * Wide steps are used only when destination and source have the same
 * alignment within 8 bytes, so every 8-byte access is aligned: that is
 * correct before the MMU is on too (memory is then Device memory, where
 * an unaligned access faults), and for any memory type. The bytes that
 * end up in memory are exactly the same as with a byte loop.
 *
 * GCC would turn these loops back into calls to memcpy/memset; the
 * attribute below stops it. */

#include <stddef.h>
#include <stdint.h>

#define NO_PATTERNS __attribute__((optimize("no-tree-loop-distribute-patterns")))

NO_PATTERNS
void* memcpy(void* restrict dst, const void* restrict src, size_t n) {
    uint8_t* d = (uint8_t*)dst;
    const uint8_t* s = (const uint8_t*)src;
    if (n >= 16 && (((uintptr_t)d ^ (uintptr_t)s) & 7) == 0) {
        while ((uintptr_t)d & 7) { *d++ = *s++; n--; }
        uint64_t* dw = (uint64_t*)d;
        const uint64_t* sw = (const uint64_t*)s;
        while (n >= 32) {
            uint64_t a = sw[0], b = sw[1], c = sw[2], e = sw[3];
            dw[0] = a; dw[1] = b; dw[2] = c; dw[3] = e;
            dw += 4; sw += 4; n -= 32;
        }
        while (n >= 8) { *dw++ = *sw++; n -= 8; }
        d = (uint8_t*)dw;
        s = (const uint8_t*)sw;
    }
    while (n--) *d++ = *s++;
    return dst;
}

NO_PATTERNS
void* memmove(void* dst, const void* src, size_t n) {
    uint8_t* d = (uint8_t*)dst;
    const uint8_t* s = (const uint8_t*)src;
    if (d == s || n == 0) return dst;
    /* forward is safe unless the destination starts inside the source */
    if (d < s || d >= s + n) return memcpy(dst, src, n);
    /* backward, from the end */
    d += n;
    s += n;
    if (n >= 16 && (((uintptr_t)d ^ (uintptr_t)s) & 7) == 0) {
        while ((uintptr_t)d & 7) { *--d = *--s; n--; }
        uint64_t* dw = (uint64_t*)d;
        const uint64_t* sw = (const uint64_t*)s;
        while (n >= 8) { *--dw = *--sw; n -= 8; }
        d = (uint8_t*)dw;
        s = (const uint8_t*)sw;
    }
    while (n--) *--d = *--s;
    return dst;
}

NO_PATTERNS
void* memset(void* dst, int c, size_t n) {
    uint8_t* d = (uint8_t*)dst;
    uint8_t v = (uint8_t)c;
    if (n >= 16) {
        while ((uintptr_t)d & 7) { *d++ = v; n--; }
        uint64_t w = v * 0x0101010101010101ull;
        uint64_t* dw = (uint64_t*)d;
        while (n >= 32) { dw[0] = w; dw[1] = w; dw[2] = w; dw[3] = w; dw += 4; n -= 32; }
        while (n >= 8) { *dw++ = w; n -= 8; }
        d = (uint8_t*)dw;
    }
    while (n--) *d++ = v;
    return dst;
}
