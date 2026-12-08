/* NEos: where a translated program's output goes. ONE PLACE: everything
 * printf, puts, putchar, fputs, fwrite and fprintf(stdout or stderr)
 * write ends in neos_write() below, which hands the text to the terminal
 * a line at a time (term_print, terminal.nb; a line longer than the
 * terminal's 255 characters is cut into pieces). stdout is line buffered
 * (musl's stdout.c: a line goes out at its '\n', when fflush(stdout) is
 * called, or when 1 KB is waiting); stderr is not buffered.
 *
 * This file stands in for musl's system-call side of stdio
 * (__stdio_write, __stdout_write, __stdio_seek, __stdio_close, the file
 * locks and the open-file list): NEos has no files behind stdout (files
 * opened for reading have their own functions, neos_file.c). */
#include "stdio_impl.h"
#include <neos.h>

#define NEOS_LINE 255

static char line[NEOS_LINE];
static int line_n;

static void put_line(void)
{
	term_print(line, line_n);
	line_n = 0;
}

static void neos_write(const unsigned char *s, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		if (s[i] == '\n') {
			put_line();
			continue;
		}
		if (line_n == NEOS_LINE) put_line();
		line[line_n++] = s[i];
	}
}

/* musl's FILE write: what waits in the buffer, then len more bytes.
 * Everything goes out, a line left without its '\n' too (this is a
 * flush or a full buffer). */
size_t __stdio_write(FILE *f, const unsigned char *buf, size_t len)
{
	neos_write(f->wbase, f->wpos - f->wbase);
	neos_write(buf, len);
	if (line_n) put_line();
	f->wend = f->buf + f->buf_size;
	f->wpos = f->wbase = f->buf;
	return len;
}

size_t __stdout_write(FILE *f, const unsigned char *buf, size_t len)
{
	return __stdio_write(f, buf, len);
}

off_t __stdio_seek(FILE *f, off_t off, int whence)
{
	return -1;
}

int __stdio_close(FILE *f)
{
	return 0;
}

/* one thread: a FILE never needs locking */
int __lockfile(FILE *f)
{
	return 0;
}

void __unlockfile(FILE *f)
{
}

/* the list of open files (musl's ofl): files fopen opened for reading
 * (neos_file.c) are on it; fflush(NULL) goes through it */
static FILE *ofl_head;

FILE **__ofl_lock(void)
{
	return &ofl_head;
}

void __ofl_unlock(void)
{
}

/* nothing runs "at exit" in a module (fflush(stdout) shows a last line
 * that has no '\n') */
void __stdio_exit_needed(void)
{
}
