/* NEos: reading files. fopen(name, "r") opens a file on NEos's card for
 * reading; everything after that is musl's own stdio (fread fgets fgetc
 * getc ungetc fseek ftell rewind feof ferror clearerr fclose), which reads
 * through the three functions below, as musl's fmemopen and fopencookie
 * do. This file stands in for musl's fopen.c and its system calls (open,
 * readv, lseek, close).
 *
 * The card (shell/shell_host.c, the SD inspector's calls; the system's
 * modules only):
 *   host_card_read(dir, name, off, out, max)  bytes from off, -1 no file
 *   host_card_list(dir, i, out, max)          "f NAME SIZE" / "d NAME"
 * A name is "NAME" (the card's top folder) or "DIR/NAME" (one folder
 * down), as the card holds them: 8.3 names (the card's FAT has no long
 * names), any case. "./" in front is dropped. Deeper paths, and opening
 * for writing ("w", "a", "+"), fail: NULL with errno ENOENT / EROFS. No
 * files are written: NEos's modules keep what they write in their own
 * footer and blocks. */
#include "stdio_impl.h"
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <strings.h>

int host_card_read(const char *dir, const char *name, int off, char *out, int max);
int host_card_list(const char *dir, int i, char *out, int max);

#define CARD_MAX 4096           /* bytes a host_card_read gives at most */

struct card {
	char dir[64], name[64];     /* the card holds 8.3 names; elsewhere (piperun) any */
	off_t pos, size;            /* size -1: not known yet */
};

/* the file's size: from the folder's list, else by reading to its end */
static off_t card_size(struct card *c)
{
	char line[48], buf[256];
	if (c->size >= 0) return c->size;
	for (int i = 0; host_card_list(c->dir, i, line, sizeof line) >= 0; i++) {
		size_t n = strlen(c->name);
		if (line[0] == 'f' && line[1] == ' ' && !strncasecmp(line + 2, c->name, n) && line[2 + n] == ' ')
			return c->size = strtoll(line + 3 + n, 0, 10);
	}
	off_t at = 0;
	for (int k; (k = host_card_read(c->dir, c->name, at, buf, sizeof buf)) > 0; ) at += k;
	return c->size = at;
}

/* up to len bytes from the file's position into p */
static size_t card_get(struct card *c, unsigned char *p, size_t len, int *err)
{
	size_t got = 0;
	while (got < len) {
		int want = len - got > CARD_MAX ? CARD_MAX : (int)(len - got);
		int k = host_card_read(c->dir, c->name, c->pos, (char *)p + got, want);
		if (k < 0) { *err = 1; break; }
		if (k == 0) break;
		got += k;
		c->pos += k;
	}
	return got;
}

/* musl's __stdio_read, with the card in place of readv: the caller's
 * buffer first (but its last byte), then the FILE's buffer */
static size_t card_read(FILE *f, unsigned char *buf, size_t len)
{
	struct card *c = f->cookie;
	size_t first = len - !!f->buf_size;
	int err = 0;
	size_t cnt = card_get(c, buf, first, &err);
	if (cnt == first && !err) cnt += card_get(c, f->buf, f->buf_size, &err);
	if (cnt == 0) {
		f->flags |= err ? F_ERR : F_EOF;
		return 0;
	}
	if (cnt <= first) return cnt;
	cnt -= first;
	f->rpos = f->buf;
	f->rend = f->buf + cnt;
	if (f->buf_size) buf[len-1] = *f->rpos++;
	return len;
}

static off_t card_seek(FILE *f, off_t off, int whence)
{
	struct card *c = f->cookie;
	off_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? c->pos : whence == SEEK_END ? card_size(c) : -1;
	if (base < 0 || off < -base) {
		errno = EINVAL;
		return -1;
	}
	return c->pos = base + off;
}

static int card_close(FILE *f)
{
	return 0;
}

FILE *fopen(const char *restrict filename, const char *restrict mode)
{
	struct card c = { .size = -1 };
	const char *s = filename, *slash;
	char probe[1];

	if (*mode != 'r' || strchr(mode, '+')) {
		errno = EROFS;
		return 0;
	}
	while (s[0] == '.' && s[1] == '/') s += 2;
	while (*s == '/') s++;
	slash = strchr(s, '/');
	if (slash && (strchr(slash + 1, '/') || slash - s >= (int)sizeof c.dir)) {
		errno = ENOENT;
		return 0;
	}
	if (slash) {
		memcpy(c.dir, s, slash - s);
		s = slash + 1;
	}
	if (!*s || strlen(s) >= sizeof c.name || host_card_read(c.dir, s, 0, probe, 1) < 0) {
		errno = ENOENT;
		return 0;
	}
	strcpy(c.name, s);

	/* the FILE, its buffer and the card's place in one block, as musl's
	 * __fdopen lays out a FILE and its buffer */
	FILE *f = malloc(sizeof *f + UNGET + BUFSIZ + sizeof c);
	if (!f) return 0;
	memset(f, 0, sizeof *f);
	f->flags = F_NOWR;
	f->fd = -1;
	f->buf = (unsigned char *)f + sizeof *f + UNGET;
	f->buf_size = BUFSIZ;
	f->lbf = EOF;
	f->cookie = f->buf + BUFSIZ;
	memcpy(f->cookie, &c, sizeof c);
	f->read = card_read;
	f->seek = card_seek;
	f->close = card_close;
	f->lock = -1;
	return __ofl_add(f);
}
