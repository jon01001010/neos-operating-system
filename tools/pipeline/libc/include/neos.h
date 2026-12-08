/* neos.h: calling other NEos modules from translated C.
 *
 * A C function declared and not defined in the program becomes a call
 * through the kernel, by name, to the module that exports it
 * (tools/pipeline/NEOS-STATUS.md). Each module has its own memory, so a
 * pointer into this module's memory means nothing to the other one; a
 * piece of memory to hand over is declared with these types, and the
 * kernel copies it (at most 4 KB a call):
 *   const neos_buf *p, int n   the n bytes at p are copied to the callee
 *   neos_out *p, int n         the callee writes up to n bytes, copied back
 * The translator sees the type names in the C's debug information and
 * writes `buf` / `out` in the module's extern line for them. */
#ifndef _NEOS_H
#define _NEOS_H

typedef char neos_buf;
typedef char neos_out;

/* the terminal (terminal.nb): one line of text into its history */
void term_print(const neos_buf *text, int n);

#endif
