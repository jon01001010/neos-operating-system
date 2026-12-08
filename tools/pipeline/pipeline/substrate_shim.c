/* substrate_shim.c — pipeline-land stand-ins for memcpy.nb, string.nb, fmt.nb
 *
 * On the real NEos substrate, these come from the corresponding .nb modules
 * loaded by the kernel. In pipeline tests, the JS-derived module's calls
 * to these names link against this shim instead.
 */
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

/* memcpy.nb */
void mcpy(int dest, int src, int len)  { memcpy((void*)(intptr_t)dest, (void*)(intptr_t)src, (size_t)(unsigned)len); }
void mset(int dest, int val, int len)  { memset((void*)(intptr_t)dest, val & 0xff, (size_t)(unsigned)len); }
void mmove(int dest, int src, int len) { memmove((void*)(intptr_t)dest, (void*)(intptr_t)src, (size_t)(unsigned)len); }
int  mcmp(int a, int b, int len)       { return memcmp((void*)(intptr_t)a, (void*)(intptr_t)b, (size_t)(unsigned)len); }
void mzero(int dest, int len)          { memset((void*)(intptr_t)dest, 0, (size_t)(unsigned)len); }

/* string.nb — atoi and memset are libc names already; NB calls
 * `atoi` and `memset` resolve to libc directly under qemu. We provide
 * `str_len` since it has a custom signature. */
int str_len(int addr) { return (int)strlen((const char*)(intptr_t)addr); }

/* fmt.nb — extremely simple: stash last buffer + length here */
static int g_fmt_len = 0;
void fmt_init(void) { g_fmt_len = 0; }
void fmt_int(int val, int dest) {
    char *p = (char*)(intptr_t)dest;
    int n = sprintf(p, "%d", val);
    g_fmt_len = n;
}
void fmt_hex(int val, int dest) {
    char *p = (char*)(intptr_t)dest;
    int n = sprintf(p, "%x", (unsigned)val);
    g_fmt_len = n;
}
void fmt_float(float val, int dec, int dest) {
    char *p = (char*)(intptr_t)dest;
    int n = sprintf(p, "%.*f", dec, val);
    g_fmt_len = n;
}
int fmt_len(void) { return g_fmt_len; }
