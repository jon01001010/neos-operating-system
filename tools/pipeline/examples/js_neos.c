/* js_neos.c: NEos's calls to MuJS (third_party/mujs, Artifex's MuJS
 * 1.3.7, ISC licence, unchanged: an ECMAScript 5 interpreter), made into
 * the module js.nb by tools/pipeline/c2nb.sh (--public js_neos.c: only
 * these functions are exported; MuJS's own API stays inside the module).
 *
 * Another module has its own memory, so a MuJS pointer means nothing to
 * it. Everything here takes text and gives text:
 *
 *   js_eval(code, out, max)   run code (a script); its value as text, as
 *                             MuJS's own shell shows it (repr: a string
 *                             in quotes, an array as [1,2]; undefined: ""
 *                             and 0). An error (a syntax error, an
 *                             exception nobody caught): its text, -1.
 *   js_result(off, out, max)  a piece of the last result (or error text)
 *   js_clear(), js_append(piece)
 *                             code longer than one call: kept in pieces,
 *                             then js_eval("", ...) runs the kept code
 *                             (and forgets it)
 *   js_reset()                a fresh interpreter (globals forgotten)
 *   js_version()              prints MuJS's version; = 10305
 *
 * The interpreter stays between calls: globals a script defines are
 * there for the next one. print(a, b, ...) prints a line (the C
 * library's stdout: NEos's terminal), console.log the same.
 *
 * If NEos stops a js_eval half way (a trap: its instruction budget, a
 * full stack), the next js_eval starts a fresh interpreter (`busy`).
 *
 * Results: the whole length is returned; at most max-1 bytes and a 0 go
 * into out (the kernel copies 4 KB a call); out 0 (from the terminal:
 * `call js_eval "..." 0 0`) prints it instead. A text with no double
 * quote in it may use 'single quotes', as JavaScript does anyway.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mujs.h"

static js_State *J;
static char *code;             /* the kept code (js_append) */
static size_t code_len, code_cap;
static char *last;             /* the last result (js_result) */
static size_t last_len;
static int busy;               /* a js_eval running: still 1 at the next one
                                * when NEos stopped the last one (a trap:
                                * its 256-deep calls, its instruction
                                * budget); the interpreter is then made anew */

static void print_fn(js_State *J)
{
	int i, top = js_gettop(J);
	for (i = 1; i < top; ++i) {
		const char *s = js_tostring(J, i);
		if (i > 1) putchar(' ');
		fputs(s, stdout);
	}
	putchar('\n');
	js_pushundefined(J);
}

static void report_fn(js_State *J, const char *message)
{
	fprintf(stderr, "%s\n", message);
}

static js_State *state(void)
{
	if (!J) {
		J = js_newstate(NULL, NULL, 0);
		if (!J) return NULL;
		js_setreport(J, report_fn);
		js_newcfunction(J, print_fn, "print", 0);
		js_setglobal(J, "print");
		js_dostring(J, "var console = { log: print };");
	}
	return J;
}

/* the result: kept, copied into out (or printed); its whole length */
static int give(const char *s, char *out, int max)
{
	char *c = strdup(s ? s : "");
	if (!c) return -4;
	free(last);
	last = c;
	last_len = strlen(c);
	if (out && max > 0) {
		size_t n = last_len < (size_t)max - 1 ? last_len : (size_t)max - 1;
		memcpy(out, c, n);
		out[n] = 0;
	} else if (!out && last_len) {
		printf("%s\n", c);
	}
	return (int)last_len;
}

int eval(const char *text, char *out, int max)
{
	int r;
	char *kept = NULL;
	if (busy) {
		/* the last js_eval was stopped half way: MuJS's state is not to
		 * be trusted (and its memory not freed: it may be half changed) */
		J = NULL;
		busy = 0;
	}
	if (!state()) { give("out of memory", out, max); return -4; }
	busy = 1;
	if (!text || !*text) { kept = code; code = NULL; code_len = code_cap = 0; text = kept ? kept : ""; }
	if (js_ploadstring(J, "[neos]", text)) {
		give(js_trystring(J, -1, "Error"), out, max);
		js_pop(J, 1);
		free(kept);
		busy = 0;
		return -1;
	}
	js_pushundefined(J);
	if (js_pcall(J, 0)) {
		give(js_trystring(J, -1, "Error"), out, max);
		js_pop(J, 1);
		free(kept);
		busy = 0;
		return -1;
	}
	if (js_isdefined(J, -1)) r = give(js_tryrepr(J, -1, "can't convert to string"), out, max);
	else r = give("", out, max);
	js_pop(J, 1);
	free(kept);
	busy = 0;
	return r;
}

/* a piece of the last result from off: bytes given (0 at the end) */
int result(int off, char *out, int max)
{
	if (!last || off < 0 || (size_t)off >= last_len || max <= 0) { if (out && max > 0) out[0] = 0; return 0; }
	size_t n = last_len - (size_t)off;
	if (n > (size_t)max - 1) n = (size_t)max - 1;
	if (out) { memcpy(out, last + off, n); out[n] = 0; }
	else printf("%.*s\n", (int)n, last + off);
	return (int)n;
}

/* the kept code: emptied; a piece added; its length */
int clear(void)
{
	free(code);
	code = NULL;
	code_len = code_cap = 0;
	return 0;
}

int append(const char *piece)
{
	size_t n = strlen(piece);
	if (code_len + n + 1 > code_cap) {
		size_t cap = code_cap ? code_cap : 4096;
		while (cap < code_len + n + 1) cap *= 2;
		char *d = realloc(code, cap);
		if (!d) return -4;
		code = d;
		code_cap = cap;
	}
	memcpy(code + code_len, piece, n + 1);
	code_len += n;
	return (int)code_len;
}

/* a fresh interpreter: everything the scripts made is gone */
int reset(void)
{
	if (J) js_freestate(J);
	J = NULL;
	return state() ? 0 : -4;
}

/* MuJS's version, printed: a quick check from the terminal */
int version(void)
{
	printf("MuJS %d.%d.%d (translated by tools/pipeline)\n", JS_VERSION_MAJOR, JS_VERSION_MINOR, JS_VERSION_PATCH);
	return JS_VERSION;
}
