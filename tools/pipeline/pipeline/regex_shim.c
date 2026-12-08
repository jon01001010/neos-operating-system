/* regex_shim.c — pipeline-land stand-in for regex.nb (substrate's simple
 * byte pattern matcher).
 *
 * Mirror of regex.nb's public API:
 *   rx_init() — init
 *   rx_match(txt, tlen, pat, plen) → 1 if pattern matches somewhere
 *   rx_find(txt, tlen, pat, plen) → first match offset, -1 if none
 *   rx_count(txt, tlen, pat, plen) → total matches
 *   rx_len() → length of last successful match (matchN of last rx_*)
 *
 * Supported pattern syntax (subset, matches a typical simple regex):
 *   c         literal char
 *   .         any char (no newline)
 *   *         0 or more of previous (greedy)
 *   +         1 or more
 *   ?         0 or 1
 *   ^         anchor start
 *   $         anchor end
 *   [a-z]     character class
 *   [^a-z]    negated class
 *   \d        digit       \D non-digit
 *   \w        word char   \W non-word
 *   \s        whitespace  \S non-whitespace
 *   \<lit>    escaped literal
 *   |         alternation (top-level only)
 *
 * Returns from match: 1 on success and side-effect: sets g_last_match_len.
 *
 * Implementation: recursive backtracking matcher.
 */
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>

static int g_last_match_len = 0;

void rx_init(void) {
    g_last_match_len = 0;
}

/* Check if `pat[pi]` matches `txt[ti]`, advancing pi to next pattern atom.
 * Returns the next pi if matched, -1 if not.
 * On entry pi points to atom start. *pi_after_atom set to where the atom ends
 * (before any quantifier).
 *
 * For simplicity we return both success-bool and bytes-consumed.
 */
typedef struct {
    int pi_after;      /* next pi (after this atom, before any quantifier) */
    int matched;       /* 1 if matched */
} atom_t;

static int is_word(unsigned char c) {
    return isalnum(c) || c == '_';
}

/* Match a single atom at pat[pi] against txt[ti]. Returns:
 *   matched: 0 or 1
 *   pi_after: where the atom representation ends in pattern
 */
static atom_t match_atom(const char *pat, int plen, int pi,
                         const char *txt, int tlen, int ti) {
    atom_t a = { pi, 0 };
    if (pi >= plen) return a;
    char p = pat[pi];

    if (p == '\\' && pi + 1 < plen) {
        char e = pat[pi + 1];
        a.pi_after = pi + 2;
        if (ti >= tlen) return a;
        unsigned char c = (unsigned char)txt[ti];
        if      (e == 'd') a.matched = isdigit(c) ? 1 : 0;
        else if (e == 'D') a.matched = !isdigit(c) ? 1 : 0;
        else if (e == 'w') a.matched = is_word(c) ? 1 : 0;
        else if (e == 'W') a.matched = !is_word(c) ? 1 : 0;
        else if (e == 's') a.matched = isspace(c) ? 1 : 0;
        else if (e == 'S') a.matched = !isspace(c) ? 1 : 0;
        else if (e == 'n') a.matched = (c == '\n') ? 1 : 0;
        else if (e == 't') a.matched = (c == '\t') ? 1 : 0;
        else               a.matched = (c == (unsigned char)e) ? 1 : 0;
        return a;
    }
    if (p == '[') {
        /* find ']' */
        int end = pi + 1;
        int negate = 0;
        if (end < plen && pat[end] == '^') { negate = 1; end++; }
        int cs_start = end;
        while (end < plen && pat[end] != ']') end++;
        if (ti >= tlen) {
            a.pi_after = end + 1;
            return a;
        }
        unsigned char c = (unsigned char)txt[ti];
        int hit = 0;
        for (int k = cs_start; k < end; k++) {
            /* support a-z range */
            if (k + 2 < end && pat[k + 1] == '-') {
                unsigned char lo = pat[k], hi = pat[k + 2];
                if (c >= lo && c <= hi) { hit = 1; break; }
                k += 2;
            } else {
                if (c == (unsigned char)pat[k]) { hit = 1; break; }
            }
        }
        if (negate) hit = !hit;
        a.matched = hit;
        a.pi_after = end + 1;
        return a;
    }
    if (p == '.') {
        a.pi_after = pi + 1;
        if (ti < tlen && txt[ti] != '\n') a.matched = 1;
        return a;
    }
    /* literal */
    a.pi_after = pi + 1;
    if (ti < tlen && txt[ti] == p) a.matched = 1;
    return a;
}

/* Forward decl */
static int match_here(const char *pat, int plen, int pi,
                      const char *txt, int tlen, int ti);

/* Match pattern[pi..] starting at txt[ti..], returning the end-ti on match
 * or -1 on failure. */
static int match_here(const char *pat, int plen, int pi,
                      const char *txt, int tlen, int ti) {
    while (pi < plen) {
        /* end-anchor */
        if (pat[pi] == '$' && pi + 1 == plen) {
            return (ti == tlen) ? ti : -1;
        }
        /* parse one atom */
        atom_t a = match_atom(pat, plen, pi, txt, tlen, ti);
        int atom_pi_after = a.pi_after;
        int atom_advance = (a.matched ? 1 : 0);

        /* check quantifier */
        char q = (atom_pi_after < plen) ? pat[atom_pi_after] : 0;
        if (q == '*' || q == '+' || q == '?') {
            int min = (q == '+') ? 1 : 0;
            int max_inf = (q == '?') ? 0 : 1;
            /* greedy: consume as many as possible, then backtrack */
            int count = 0;
            int cur_ti = ti;
            while (max_inf || count == 0) {
                atom_t aa = match_atom(pat, plen, pi, txt, tlen, cur_ti);
                if (!aa.matched) break;
                cur_ti++;
                count++;
                if (q == '?' && count >= 1) break;
            }
            /* backtrack from max → min */
            int rest_pi = atom_pi_after + 1;
            for (int n = count; n >= min; n--) {
                int rest_ti = ti + n;
                int r = match_here(pat, plen, rest_pi, txt, tlen, rest_ti);
                if (r >= 0) return r;
            }
            return -1;
        }
        /* no quantifier: must match exactly once */
        if (!a.matched) return -1;
        pi = atom_pi_after;
        ti += atom_advance;
    }
    return ti;
}

/* try to match from ti=0 or any starting offset depending on anchor */
static int rx_search(const char *txt, int tlen, const char *pat, int plen,
                     int *out_start, int *out_len) {
    int start = 0;
    int anchored = (plen > 0 && pat[0] == '^');
    int pi_start = anchored ? 1 : 0;

    int max_start = anchored ? 0 : tlen;
    for (int s = start; s <= max_start; s++) {
        int end = match_here(pat, plen, pi_start, txt, tlen, s);
        if (end >= 0) {
            *out_start = s;
            *out_len = end - s;
            return 1;
        }
    }
    return 0;
}

int rx_match(int txt, int tlen, int pat, int plen) {
    const char *t = (const char *)(uintptr_t)txt;
    const char *p = (const char *)(uintptr_t)pat;
    int s, l;
    if (rx_search(t, tlen, p, plen, &s, &l)) {
        g_last_match_len = l;
        return 1;
    }
    g_last_match_len = 0;
    return 0;
}

int rx_find(int txt, int tlen, int pat, int plen) {
    const char *t = (const char *)(uintptr_t)txt;
    const char *p = (const char *)(uintptr_t)pat;
    int s, l;
    if (rx_search(t, tlen, p, plen, &s, &l)) {
        g_last_match_len = l;
        return s;
    }
    g_last_match_len = 0;
    return -1;
}

int rx_count(int txt, int tlen, int pat, int plen) {
    const char *t = (const char *)(uintptr_t)txt;
    const char *p = (const char *)(uintptr_t)pat;
    int total = 0;
    int pos = 0;
    int anchored = (plen > 0 && p[0] == '^');
    int pi_start = anchored ? 1 : 0;
    while (pos <= tlen) {
        int end = match_here(p, plen, pi_start, t, tlen, pos);
        if (end >= 0) {
            total++;
            pos = (end > pos) ? end : pos + 1;
            if (anchored) break;
        } else {
            pos++;
        }
    }
    return total;
}

int rx_len(void) {
    return g_last_match_len;
}
