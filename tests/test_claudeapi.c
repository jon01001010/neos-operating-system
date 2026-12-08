/* test_claudeapi.c: the Claude API agent loop (claudeapi.nb) with the real
 * terminal (terminal.nb), no network and no Pi.
 *
 * Both modules run in the real parser and interpreter. A small stand-in
 * for the kernel joins them: a call to a function another module exports
 * goes to that module, with `buf`, `out` and `str` arguments copied into
 * the callee's memory and back as the kernel's bridge does. The network
 * functions (https_open/write/read/close) are played here: what is
 * written is kept as the request, and canned answers are read back,
 * one per request. Other host functions are stubs.
 *
 * Typed into the terminal, key by key: `agent key ...`, then `> ...`.
 * Checked: the key only as stars in the terminal (and nowhere in its
 * memory), the request's headers and its body (valid JSON, the person's
 * message, the system block), a chunked answer with a thinking block,
 * text and a tool call; the tool call run in the terminal (marked
 * agent$) and its output sent back as a tool_result; the answer's
 * content array sent back byte for byte; escapes and \u decoded; an
 * HTTP error, a refusal, an answer cut at max_tokens (its tool call not
 * run), and no network.
 *
 * The HTTP is http.nb's, loaded beside them (its https_* calls are the
 * played network). With cjson.nb (and f64.nb, i64.nb: cJSON's numbers)
 * given, the answers are read through it, as on the Pi; without it by
 * claudeapi's own small reader, as on the watch (make check runs both).
 *
 * usage: apitest terminal.nb claudeapi.nb agentinfo.nb agentdo.nb chat.nb
 *                http.nb [cjson.nb f64.nb i64.nb]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdint.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"

static int fails;
#define CHECK(c, msg) do { if (c) printf("  %-62s OK\n", msg); \
    else { printf("  %-62s FAILED\n", msg); fails++; } } while (0)

/* ── modules and their externs ── */
enum { T_I32, T_BUF, T_OUT, T_STR };
typedef struct { char name[64]; int np, ret, type[8]; } ext;
typedef struct {
    const char* path; char* src; nb_program* p; char name[64]; long long insns, calls;
    ext ex[64]; int nex;
    char exports[128][64]; int nexp;
} module;
static module mods[16];
static int nmods;

typedef struct { module* m; ext* e; } bind_ctx;

static char* slurp(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) { printf("cannot open %s\n", path); exit(1); }
    char* s = malloc(1 << 21 << 1);
    size_t n = fread(s, 1, (1 << 22) - 1, f); s[n] = 0; fclose(f);
    return s;
}
static void rd(nb_program* p, uint32_t a, void* o, size_t n) { size_t g; nb_program_mem_read(p, a, o, n, &g); }
static void wr(nb_program* p, uint32_t a, const void* s, size_t n) { nb_program_mem_write(p, a, s, n); }
static uint32_t rd32(nb_program* p, uint32_t a) { uint32_t v = 0; rd(p, a, &v, 4); return v; }

static void parse_meta(module* m) {
    const char* s = m->src;
    for (const char* l = s; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) {
        if (!strncmp(l, "// extern ", 10)) {
            ext* e = &m->ex[m->nex++];
            const char* q = l + 10;
            e->ret = strncmp(q, "void", 4) != 0;
            q = strchr(q, ' ') + 1;
            int k = 0; while (q[k] != '(') { e->name[k] = q[k]; k++; } e->name[k] = 0;
            q += k + 1;
            while (*q != ')') {
                while (*q == ' ' || *q == ',') q++;
                if (*q == ')') break;
                e->type[e->np++] = !strncmp(q, "buf", 3) ? T_BUF : !strncmp(q, "out", 3) ? T_OUT
                                 : !strncmp(q, "str", 3) ? T_STR : T_I32;
                while (*q != ',' && *q != ')') q++;
            }
        }
        if (!strncmp(l, "export func ", 12)) {
            int k = 0; const char* q = l + 12;
            while (q[k] && q[k] != ' ' && q[k] != '\n') { m->exports[m->nexp][k] = q[k]; k++; }
            m->exports[m->nexp++][k] = 0;
        }
    }
}
static module* provider(const char* fn) {
    for (int i = 0; i < nmods; i++)
        for (int j = 0; j < mods[i].nexp; j++) if (!strcmp(mods[i].exports[j], fn)) return &mods[i];
    return NULL;
}

/* the watch phase: calc's text, what chat shows */
static char w_calc[8192] = "// cas9: 1\n// name: calc\nstring HELP \"0-9\"\nexport func calc_tick\nend\n";
static char w_screen[16384];
static int w_loads;

/* the card's top folder, played here: one file (the key file), or none */
static char card_name[16], card_text[512];
static int card_len, card_has, card_deletable = 1, card_deletes, card_reads_other;
static char key_block[256]; static int key_block_n = -1;

/* ── the network, played here ── */
static int net_on = 1;
/* claudeapi's footer key ask_first: -1 its default (0: every line runs
 * at once), else what the test sets */
static int ask_first = -1;
static char req[1 << 20]; static int reqn;          /* the last request */
static char reqs[48][1 << 19]; static int reqns[48]; static int nreq;
static const char* answers[64]; static int nans, ans_i, ans_pos, opened;

static char* info_src;   /* agentinfo.nb, when given */

/* the brief's first and last entry (tools/agent_brief.txt, the agent's
 * notes), as they appear in a request's JSON: " and \ escaped */
static char brief_first[1024], brief_last[1024];
static void brief_esc(char* d, const char* s, size_t n) {
    size_t k = 0;
    for (size_t i = 0; i < n && k + 3 < sizeof brief_first; i++) {
        if (s[i] == '"' || s[i] == '\\') d[k++] = '\\';
        d[k++] = s[i];
    }
    d[k] = 0;
}
static void brief_load(void) {
    static char t[32768];
    FILE* f = fopen("tools/agent_brief.txt", "rb");
    size_t n = f ? fread(t, 1, sizeof t - 1, f) : 0;
    if (f) fclose(f);
    t[n] = 0;
    while (n > 0 && t[n - 1] == '\n') t[--n] = 0;
    if (!n) return;
    const char* e = strchr(t, '\n');
    brief_esc(brief_first, t, e ? (size_t)(e - t) : n);
    const char* l = strrchr(t, '\n');
    l = l ? l + 1 : t;
    brief_esc(brief_last, l, strlen(l));
}
static const char* data_block(const char* mod, const char* name, int* n) {
    static char out[32768];
    char pat[64];
    snprintf(pat, sizeof pat, "\n// data %s\n", name);
    const char* from = !strcmp(mod, "agentinfo") ? info_src : !strcmp(mod, "claudeapi") ? mods[1].src : NULL;
    const char* s = from ? strstr(from, pat) : NULL;
    *n = 0;
    if (!s) return out;
    s += strlen(pat);
    while (!strncmp(s, "//|", 3)) {
        s += 3; if (*s == ' ') s++;
        const char* e = strchr(s, '\n');
        memcpy(out + *n, s, (size_t)(e - s)); *n += (int)(e - s);
        out[(*n)++] = '\n';
        s = e + 1;
    }
    if (*n) (*n)--;   /* no newline after the last line */
    return out;
}

static int call_into(module* to, const char* fn, int32_t* args, int n);

/* host_data_read_at(mod, blk, off, dst, n): the block's text from off */
static int data_at(module* m, const char* blk, int off, uint32_t dst, int n) {
    char pat[64];
    snprintf(pat, sizeof pat, "\n// data %s\n", blk);
    const char* s = strstr(m->src, pat);
    if (!s) return -1;
    s += strlen(pat);
    static char* buf; static size_t cap; size_t len = 0;
    while (!strncmp(s, "//|", 3)) {
        s += 3; if (*s == ' ') s++;
        const char* e = strchr(s, '\n');
        size_t k = (size_t)(e - s);
        if (len + k + 2 > cap) { cap = (len + k + 2) * 2; buf = realloc(buf, cap); }
        memcpy(buf + len, s, k); len += k; buf[len++] = '\n';
        s = e + 1;
    }
    if (len) len--;
    if (off > (int)len) off = (int)len;
    if (n > (int)len - off) n = (int)len - off;
    wr(m->p, dst, buf + off, (size_t)n);
    return n;
}

static int h_bridge(void* u, int32_t* st, int* sp) {
    bind_ctx* c = u;
    ext* e = c->e;
    *sp -= e->np;
    int32_t* a = st + *sp;
    int32_t v = 0;
    nb_program* from = c->m->p;
    if (!strcmp(e->name, "host_providers")) {
        char nm[64] = { 0 }; rd(from, (uint32_t)a[0], nm, 63);
        v = provider(nm) != NULL || (net_on && !strncmp(nm, "https_", 6));
    } else if (!strcmp(e->name, "host_cas10_num")) {
        v = a[3];                                   /* a footer number: its default */
    } else if (!strcmp(e->name, "host_cas10_get")) {
        char k[32] = { 0 }; rd(from, (uint32_t)a[1], k, 31);
        v = a[2];                                   /* every footer key at its default */
        if (!strcmp(k, "ask_first") && ask_first >= 0) v = ask_first;   /* but ask_first as the test sets it */
    } else if (!strcmp(e->name, "host_data_read")) {
        char m[64] = { 0 }, b[32] = { 0 };
        rd(from, (uint32_t)a[0], m, 63); rd(from, (uint32_t)a[1], b, 31);
        int n = 0; const char* t = data_block(m, b, &n);
        if (n) {
            if (n > a[3]) n = a[3];
            wr(from, (uint32_t)a[2], t, (size_t)n); v = n;
        } else v = -1;
    } else if (!strcmp(e->name, "host_data_read_at")) {
        char m[64] = { 0 }, b[32] = { 0 };
        rd(from, (uint32_t)a[0], m, 63); rd(from, (uint32_t)a[1], b, 31);
        v = strcmp(m, c->m->name) ? -1 : data_at(c->m, b, a[2], (uint32_t)a[3], a[4]);
    } else if (!strcmp(e->name, "host_kmod_count")) {              /* the watch: agentdo's `modules` */
        v = 4;
    } else if (!strcmp(e->name, "host_kmod_name")) {
        /* as the kernel's (host_kreg.c): the name's bytes, no 0 after;
         * settings stands for a parked module (only its header held) */
        const char* nm[] = { "settings", "host_log", "calc", "chat" };
        v = -1;
        if (a[0] >= 0 && a[0] < 4) { v = (int)strlen(nm[a[0]]); if (v > a[2]) v = a[2]; wr(from, (uint32_t)a[1], nm[a[0]], (size_t)v); }
    } else if (!strcmp(e->name, "host_cas9_get")) {
        char nm[64] = { 0 }, k[24] = { 0 }; rd(from, (uint32_t)a[0], nm, 63); rd(from, (uint32_t)a[1], k, 23);
        v = -1;
        if (!strcmp(k, "name") && (!strcmp(nm, "settings") || !strcmp(nm, "calc") || !strcmp(nm, "chat"))) {
            v = (int)strlen(nm); wr(from, (uint32_t)a[2], nm, (size_t)v + 1);
        }
    } else if (!strcmp(e->name, "host_mod_lines")) {               /* the watch: agentdo's shell */
        char nm[64] = { 0 }; rd(from, (uint32_t)a[0], nm, 63);
        v = !strcmp(nm, "calc") ? 3 : -1;
    } else if (!strcmp(e->name, "host_mod_text")) {
        char nm[64] = { 0 }; rd(from, (uint32_t)a[0], nm, 63);
        int len = (int)strlen(w_calc), k = len - a[1];
        if (k > a[3]) k = a[3];
        if (k < 0) k = 0;
        v = strcmp(nm, "calc") ? -1 : k;
        if (v > 0) wr(from, (uint32_t)a[2], w_calc + a[1], (size_t)k);
    } else if (!strcmp(e->name, "host_replace_source")) {
        rd(from, (uint32_t)a[0], w_calc, (size_t)a[1]); w_calc[a[1]] = 0; w_loads++; v = 0;
    } else if (!strcmp(e->name, "host_load_last")) {
        const char* m = "loaded calc: 99 bytes of NB"; v = (int)strlen(m);
        wr(from, (uint32_t)a[1], m, (size_t)v + 1);
    } else if (!strcmp(e->name, "host_card_read")) {
        char d[16] = { 0 }, nm[16] = { 0 };
        rd(from, (uint32_t)a[0], d, 15); rd(from, (uint32_t)a[1], nm, 15);
        if (d[0]) card_reads_other++;              /* "1:" ...: no such volume here */
        v = -1;
        if (!d[0] && card_has && !strcasecmp(nm, card_name)) {
            int k = card_len - a[2]; if (k > a[4]) k = a[4]; if (k < 0) k = 0;
            wr(from, (uint32_t)a[3], card_text + a[2], (size_t)k); v = k;
        }
    } else if (!strcmp(e->name, "host_card_delete")) {
        char d[16] = { 0 }, nm[16] = { 0 };
        rd(from, (uint32_t)a[0], d, 15); rd(from, (uint32_t)a[1], nm, 15);
        v = -1;
        if (!d[0] && card_has && card_deletable && !strcasecmp(nm, card_name)) { card_has = 0; card_deletes++; v = 0; }
    } else if (!strcmp(e->name, "host_data_write")) {
        char b[32] = { 0 }; rd(from, (uint32_t)a[1], b, 31);
        if (!strcmp(b, "key") && a[3] < (int)sizeof key_block) { rd(from, (uint32_t)a[2], key_block, (size_t)a[3]); key_block[a[3]] = 0; key_block_n = a[3]; }
        if (!strcmp(b, "~screen") && a[3] < (int)sizeof w_screen) { rd(from, (uint32_t)a[2], w_screen, (size_t)a[3]); w_screen[a[3]] = 0; }
        v = a[3];
    } else if (!strcmp(e->name, "https_open")) {
        char host[64] = { 0 }; rd(from, (uint32_t)a[0], host, 63);
        v = ((!strcmp(host, "api.anthropic.com") && a[1] == 443) ||
             (!strcmp(host, "192.168.1.50") && a[1] == 9931)) ? 7 : -5;
        reqn = 0; ans_pos = 0; opened++;
    } else if (!strcmp(e->name, "https_write")) {
        if (a[0] == 7 && a[2] > 0 && a[2] <= 4096 && reqn + a[2] < (int)sizeof req) {
            rd(from, (uint32_t)a[1], req + reqn, (size_t)a[2]); reqn += a[2]; v = a[2];
        } else v = -1;
    } else if (!strcmp(e->name, "https_read")) {
        const char* r = ans_i < nans ? answers[ans_i] : "";
        int left = (int)strlen(r) - ans_pos, k = left < a[2] ? left : a[2];
        if (k > 1000) k = 1000;                     /* small reads, as a socket gives */
        if (k > 0) { wr(from, (uint32_t)a[1], r + ans_pos, (size_t)k); ans_pos += k; }
        v = k;
    } else if (!strcmp(e->name, "https_close")) {
        req[reqn] = 0;
        if (nreq < 48) { memcpy(reqs[nreq], req, (size_t)reqn + 1); reqns[nreq++] = reqn; }
        ans_i++;
    } else {
        module* to = provider(e->name);
        if (to && to != c->m) {
            /* the kernel's bridge: buffers into the top of the callee's memory */
            uint32_t scratch = (uint32_t)nb_program_mem_size(to->p) - 16384, at = scratch;
            int32_t args[8]; uint32_t back_to[8] = { 0 }, back_at[8] = { 0 }, back_n[8] = { 0 };
            static uint8_t tmp[4096];
            for (int i = 0; i < e->np; i++) {
                args[i] = a[i];
                if (e->type[i] == T_I32) continue;
                int len = e->type[i] == T_STR ? 0 : a[i + 1];
                if (e->type[i] == T_STR) { rd(from, (uint32_t)a[i], tmp, 4095); tmp[4095] = 0; len = (int)strlen((char*)tmp) + 1; }
                else { if (len > 4096) len = 4096; if (len < 0) len = 0; if (e->type[i] == T_BUF) rd(from, (uint32_t)a[i], tmp, (size_t)len); }
                if (e->type[i] != T_OUT) wr(to->p, at, tmp, (size_t)len);
                else { back_to[i] = (uint32_t)a[i]; back_at[i] = at; back_n[i] = (uint32_t)len; }
                args[i] = (int32_t)at; at += 4096;
                if (e->type[i] != T_STR && i + 1 < e->np && len < a[i + 1]) args[i + 1] = len;
            }
            v = call_into(to, e->name, args, e->np);
            for (int i = 0; i < e->np; i++)
                if (back_n[i]) {
                    uint32_t n = back_n[i];          /* all of it, as the kernel */
                    rd(to->p, back_at[i], tmp, n); wr(from, back_to[i], tmp, n);
                }
        }
    }
    if (e->ret) st[(*sp)++] = v;
    return 0;
}

static int call_into(module* to, const char* fn, int32_t* args, int n) {
    nb_interp_opts o = { 0 }; o.instructions_max = 2000000000;
    nb_interp_result r = nb_interp_call(to->p, fn, args, n, &o);
    if (r.trapped) { printf("  trap in %s: %s\n", fn, o.trap_msg); fails++; for (int q = 0; q < n; q++) printf(" %d", args[q]); printf("\n"); }
    to->insns += r.insn_count; to->calls++;
    return r.value;
}

static void load(module* m, const char* path) {
    m->path = path; m->src = slurp(path);
    { const char* nm = strstr(m->src, "// name: "); int k = 0; if (nm) for (nm += 9; nm[k] && nm[k] != '\n' && k < 63; k++) m->name[k] = nm[k]; m->name[k] = 0; }
    parse_meta(m);
    nb_host_binding* hb = calloc((size_t)m->nex, sizeof *hb);
    for (int i = 0; i < m->nex; i++) {
        bind_ctx* c = calloc(1, sizeof *c); c->m = m; c->e = &m->ex[i];
        hb[i].name = m->ex[i].name; hb[i].n_params = m->ex[i].np; hb[i].returns = m->ex[i].ret;
        hb[i].fn = h_bridge; hb[i].user = c;
    }
    nb_module* pm = nb_parse(m->src, path);
    nb_bytecode* bc = nb_emit_bytecode(pm, 1);
    if (!bc) { printf("%s: emit failed\n", path); exit(1); }
    m->p = nb_program_link(bc, hb, m->nex);
    if (!m->p) { printf("%s: link failed\n", path); exit(1); }
    const nb_meta* meta = nb_module_meta(pm);
    if (meta && meta->memory > 0) nb_program_set_initial_pages(m->p, meta->memory);
}

/* ── the terminal, as a person uses it ── */
#define TERM (&mods[0])
#define API (&mods[1])
static void type_line(const char* s) {
    for (; *s; s++) { int32_t c = (unsigned char)*s; call_into(TERM, "term_write_char", &c, 1); }
    call_into(TERM, "term_dispatch", 0, 0);
}
/* the terminal's history, oldest first, one line per \n */
static char hist[200000];
/* the line (from 0) of a window's text on which the last `what` stands:
 * what winedit hands a module's click as its row; -1 if not there */
static int line_of(const char* scr, const char* what) {
    const char* at = NULL;
    for (const char* h = scr; (h = strstr(h, what)); h++) at = h;
    if (!at) return -1;
    int n = 0;
    for (const char* h = scr; h < at; h++) n += *h == '\n';
    return n;
}

static const char* history(void) {
    uint32_t count = rd32(TERM->p, 12), head = rd32(TERM->p, 16);
    int n = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t idx = (head + 500 - count + i) % 500;
        char l[257] = { 0 }; rd(TERM->p, 65536 + idx * 256, l, 256);
        int k = (int)strlen(l); memcpy(hist + n, l, (size_t)k); n += k; hist[n++] = '\n';
    }
    hist[n] = 0;
    return hist;
}
static void show_new(int* seen) {
    const char* h = history();
    int lines = 0;
    for (const char* p = h; *p; p++) if (*p == '\n') lines++;
    const char* p = h;
    for (int i = 0; i < lines; i++) {
        const char* e = strchr(p, '\n');
        if (i >= *seen) printf("    | %.*s\n", (int)(e - p), p);
        p = e + 1;
    }
    *seen = lines;
}

/* ── a JSON checker ── */
static const char* jv(const char* p);
static const char* jws(const char* p) { while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') p++; return p; }
static const char* jstr(const char* p) {
    if (*p != '"') return NULL;
    for (p++; *p && *p != '"'; p++) {
        if ((unsigned char)*p < 0x20) return NULL;
        if (*p == '\\') { p++; if (!strchr("\"\\/bfnrtu", *p)) return NULL; if (*p == 'u') for (int i = 0; i < 4; i++) if (!strchr("0123456789abcdefABCDEF", *++p)) return NULL; }
    }
    return *p == '"' ? p + 1 : NULL;
}
static const char* jv(const char* p) {
    p = jws(p);
    if (*p == '{' || *p == '[') {
        char close = *p == '{' ? '}' : ']';
        p = jws(p + 1);
        if (*p == close) return p + 1;
        for (;;) {
            if (close == '}') { p = jstr(jws(p)); if (!p) return NULL; p = jws(p); if (*p != ':') return NULL; p++; }
            p = jv(p); if (!p) return NULL; p = jws(p);
            if (*p == ',') { p++; continue; }
            return *p == close ? p + 1 : NULL;
        }
    }
    if (*p == '"') return jstr(p);
    if (!strncmp(p, "true", 4)) return p + 4;
    if (!strncmp(p, "false", 5)) return p + 5;
    if (!strncmp(p, "null", 4)) return p + 4;
    const char* q = p; if (*q == '-') q++;
    while ((*q >= '0' && *q <= '9') || *q == '.' || *q == 'e' || *q == 'E' || *q == '+' || *q == '-') q++;
    return q > p ? q : NULL;
}
static int json_ok(const char* s) { const char* e = jv(s); return e && *jws(e) == 0; }
static const char* body_of(const char* r) { const char* b = strstr(r, "\r\n\r\n"); return b ? b + 4 : NULL; }

static char* chunked(const char* body) {
    static char out[8192];
    int n = sprintf(out, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nTransfer-Encoding: chunked\r\n\r\n");
    size_t len = strlen(body), i = 0;
    while (i < len) {
        size_t k = len - i < 97 ? len - i : 97;
        n += sprintf(out + n, "%zx\r\n", k);
        memcpy(out + n, body + i, k); n += (int)k; i += k;
        n += sprintf(out + n, "\r\n");
    }
    sprintf(out + n, "0\r\n\r\n");
    return out;
}
static char* plain(int status, const char* body) {
    char* out = malloc(8192);
    sprintf(out, "HTTP/1.1 %d X\r\ncontent-type: application/json\r\ncontent-length: %zu\r\n\r\n%s", status, strlen(body), body);
    return out;
}

static int state(void) { return call_into(API, "api_state", 0, 0); }

/* a long answer with markdown marks, and what is to be shown */
static char long_json[4096], long_plain[2048];
static void long_answer(void) {
    const char* md = "I can see **42 modules** here. The ones called `settings`, `desktop` and `chat` are the system's own, "
        "and the examples (`example_starfield`, `fireworks`, `lava_lamp`) sit in a folder of their own. "
        "**Parked** modules keep only their header in memory; the rest of the text is read back from the card "
        "when one is woken, saved or read with `read NAME`. A footer value such as `font_size` or `bg` can be "
        "changed with set, and a whole module with edit, each after your yes. A lone * star and 2*3 stay as "
        "they are. Ask me for any module and I will read it to you, line by line, with its numbers in front.";
    snprintf(long_json, sizeof long_json, "{\"content\":[{\"type\":\"text\",\"text\":\"%s\"}],\"stop_reason\":\"end_turn\"}", md);
    int k = 0;
    for (const char* p = md; *p; p++) {
        if (*p == '`') continue;
        if (p[0] == '*' && p[1] == '*') { p++; continue; }
        long_plain[k++] = *p;
    }
    long_plain[k] = 0;
}

/* THE KEY FILE AS WINDOWS MAKES IT (2026-12-03, the real watch: a key
 * taken from claude.key, 106 characters, then HTTP 401 invalid
 * x-api-key). One card file of exactly these bytes: taken, kept, and the
 * x-api-key line of the next request byte for byte the key; the note
 * gives its shape (first 10, last 4), never the key. */
static char g_key[256];
static void key_card(const char* what, const char* bytes, int len, const char* want, int* seen) {
    char shape[64], line[160];
    int kn = (int)strlen(want);
    printf("  -- %s\n", what);
    strcpy(card_name, "CLAUDE.KEY");
    memcpy(card_text, bytes, (size_t)len); card_len = len;
    card_has = 1; card_deletable = 1; key_block_n = -1;
    call_into(API, "api_init", 0, 0);
    CHECK(key_block_n == kn && !memcmp(key_block, want, (size_t)kn), "taken: exactly the key's bytes");
    CHECK(!card_has, "the file deleted");
    if (kn >= 24) snprintf(shape, sizeof shape, "%.10s...%s", want, want + kn - 4);
    else snprintf(shape, sizeof shape, "%.3s...%s", want, want + kn - 1);
    int r0 = nreq;
    answers[nans++] = plain(200, "{\"content\":[{\"type\":\"text\",\"text\":\"ok\"}],\"stop_reason\":\"end_turn\"}");
    type_line("> hi");
    call_into(TERM, "term_tick", 0, 0);
    show_new(seen);
    snprintf(line, sizeof line, "agent: key taken from the card, the file deleted; characters: %d, %s", kn, shape);
    CHECK(strstr(history(), line) != NULL, "said: its length and shape");
    const char* h = nreq == r0 + 1 ? strstr(reqs[r0], "\r\nx-api-key: ") : NULL;
    const char* e = h ? strstr(h + 2, "\r\n") : NULL;
    CHECK(h && e && e - (h + 13) == kn && !memcmp(h + 13, want, (size_t)kn), "sent: the x-api-key line is the key, byte for byte");
    CHECK(!strstr(history(), want), "the key never printed");
}

/* http.nb (and cjson.nb with f64.nb, i64.nb) after the first n modules */
static int with_cjson;
static char** g_argv; static int g_argc;
static void load_shared(int n) {
    nmods = n;
    load(&mods[nmods++], g_argv[6]);
    /* the shared text box (every typed line's editing) */
    load(&mods[nmods++], "modules/shell/field.nb");
    load(&mods[nmods++], "modules/shell/confirm.nb");   /* asking yes / no */
    if (with_cjson) {
        module* cj = &mods[nmods];
        load(&mods[nmods++], g_argv[7]);
        load(&mods[nmods++], g_argv[8]);
        load(&mods[nmods++], g_argv[9]);
        call_into(cj, "cjson__nb_init", 0, 0);
    }
}

int main(int argc, char** argv) {
    if (argc < 7) { printf("usage: apitest terminal.nb claudeapi.nb agentinfo.nb agentdo.nb chat.nb http.nb [cjson.nb f64.nb i64.nb]\n"); return 2; }
    g_argv = argv; g_argc = argc;
    brief_load();
    with_cjson = argc > 9;
    printf("api: answers read %s\n", with_cjson ? "through cjson.nb (the Pi)" : "by claudeapi's own reader (the watch)");
    load(&mods[0], argv[1]);
    load(&mods[1], argv[2]);
    load_shared(2);
    info_src = slurp(argv[3]);
    call_into(TERM, "term_init", 0, 0);
    call_into(API, "api_init", 0, 0);
    int seen = 0;

    const char* C1 = "[{\"type\":\"thinking\",\"thinking\":\"\",\"signature\":\"EqQBCkYIBxgCKkB+sig==\"},"
                     "{\"type\":\"text\",\"text\":\"Let me look.\"},"
                     "{\"type\":\"tool_use\",\"id\":\"toolu_01A\",\"name\":\"terminal\",\"input\":{\"line\":\"help\"}}]";
    char b1[2048];
    sprintf(b1, "{\"id\":\"msg_01\",\"type\":\"message\",\"role\":\"assistant\",\"model\":\"claude-opus-5-5\","
                "\"content\":%s,\"stop_reason\":\"tool_use\",\"stop_details\":null,"
                "\"usage\":{\"input_tokens\":100,\"output_tokens\":20}}", C1);
    answers[nans++] = strdup(chunked(b1));
    answers[nans++] = plain(200, "{\"content\":[{\"type\":\"text\",\"text\":\"Done: \\\"quoted\\\" and a\\\\backslash\\nsecond line \\u00e9 \\ud83d\\ude00\"}],\"stop_reason\":\"end_turn\"}");
    answers[nans++] = plain(400, "{\"type\":\"error\",\"error\":{\"type\":\"invalid_request_error\",\"message\":\"messages: something is wrong\"}}");
    answers[nans++] = plain(200, "{\"content\":[],\"stop_reason\":\"refusal\",\"stop_details\":{\"type\":\"refusal\",\"category\":\"cyber\",\"explanation\":\"x\"}}");
    answers[nans++] = plain(200, "{\"content\":[{\"type\":\"text\",\"text\":\"Running\"},{\"type\":\"tool_use\",\"id\":\"toolu_02\",\"name\":\"terminal\",\"input\":{\"line\":\"modules\"}},{\"type\":\"tool_use\",\"id\":\"toolu_03\",\"name\":\"other\",\"input\":{}}],\"stop_reason\":\"max_tokens\"}");
    answers[nans++] = plain(200, "{\"content\":[{\"type\":\"text\",\"text\":\"ok\"}],\"stop_reason\":\"end_turn\"}");
    const char* LM1 = "{\"role\":\"assistant\",\"content\":null,\"tool_calls\":[{\"id\":\"call_1\",\"type\":\"function\","
                      "\"function\":{\"name\":\"terminal\",\"arguments\":\"{\\\"line\\\":\\\"help\\\"}\"}}]}";
    {
        char lb[1024];
        sprintf(lb, "{\"id\":\"chatcmpl-1\",\"object\":\"chat.completion\",\"choices\":[{\"index\":0,\"message\":%s,\"finish_reason\":\"tool_calls\"}]}", LM1);
        answers[nans++] = plain(200, strdup(lb));
    }
    answers[nans++] = plain(200, "{\"choices\":[{\"index\":0,\"message\":{\"role\":\"assistant\",\"content\":\"The terminal knows 12 commands.\"},\"finish_reason\":\"stop\"}]}");
    /* asking first: a line that may change something */
    const char* ASK1 = "{\"content\":[{\"type\":\"text\",\"text\":\"I will tick the clock.\"},"
                       "{\"type\":\"tool_use\",\"id\":\"toolu_W1\",\"name\":\"terminal\",\"input\":{\"line\":\"call clock_tick\"}},"
                       "{\"type\":\"tool_use\",\"id\":\"toolu_R1\",\"name\":\"terminal\",\"input\":{\"line\":\"help\"}}],"
                       "\"stop_reason\":\"tool_use\"}";
    answers[nans++] = plain(200, ASK1);
    answers[nans++] = plain(200, "{\"content\":[{\"type\":\"text\",\"text\":\"Not done, then.\"}],\"stop_reason\":\"end_turn\"}");
    answers[nans++] = plain(200, ASK1);
    answers[nans++] = plain(200, "{\"content\":[{\"type\":\"text\",\"text\":\"Ticked.\"}],\"stop_reason\":\"end_turn\"}");
    answers[nans++] = plain(200, "{\"choices\":[{\"index\":0,\"message\":{\"role\":\"assistant\",\"content\":\"Ticking.\","
                                 "\"tool_calls\":[{\"id\":\"call_W\",\"type\":\"function\",\"function\":{\"name\":\"terminal\","
                                 "\"arguments\":\"{\\\"line\\\":\\\"call clock_tick 7\\\"}\"}}]},\"finish_reason\":\"tool_calls\"}]}");
    answers[nans++] = plain(200, "{\"choices\":[{\"index\":0,\"message\":{\"role\":\"assistant\",\"content\":\"Done.\"},\"finish_reason\":\"stop\"}]}");

    puts("api: no key yet");
    type_line("> hello");
    call_into(TERM, "term_tick", 0, 0);
    show_new(&seen);
    CHECK(strstr(history(), "no API key") && opened == 0, "says so, nothing is sent");
    call_into(API, "api_clear", 0, 0);

    puts("api: the key, typed in the terminal");
    type_line("agent key sk-ant-test123");
    show_new(&seen);
    CHECK(strstr(history(), "agent key **************") != NULL, "the terminal shows it as stars");
    {
        size_t n = nb_program_mem_size(TERM->p); uint8_t* m = malloc(n); rd(TERM->p, 0, m, n);
        int found = 0;
        for (size_t i = 0; i + 6 < n; i++) if (!memcmp(m + i, "sk-ant", 6)) found = 1;
        CHECK(!found, "and the key is nowhere in the terminal's memory");
        free(m);
    }
    CHECK(state() & 2, "the agent has it");

    puts("api: a message, a tool call, the answer");
    type_line("> what can this terminal do?");
    CHECK(state() & 1, "waiting for the next tick");
    call_into(TERM, "term_tick", 0, 0);
    show_new(&seen);
    CHECK(nreq == 1, "one request sent");
    const char* r = reqs[0];
    CHECK(!strncmp(r, "POST /v1/messages HTTP/1.1\r\n", 28), "POST /v1/messages HTTP/1.1");
    CHECK(strstr(r, "\r\nhost: api.anthropic.com\r\n") && strstr(r, "\r\ncontent-type: application/json\r\n"), "host, content-type");
    CHECK(strstr(r, "\r\nanthropic-version: 2026-10-21\r\n") != NULL, "anthropic-version: 2026-10-21");
    CHECK(strstr(r, "\r\nanthropic-beta: server-side-fallback-2026-07-01\r\n") != NULL, "anthropic-beta: server-side fallbacks");
    CHECK(strstr(r, "\r\nx-api-key: sk-ant-test123\r\n") != NULL, "x-api-key: the key typed");
    const char* b = body_of(r);
    {
        const char* cl = strstr(r, "content-length: ");
        CHECK(b && cl && atoi(cl + 16) == (int)strlen(b), "content-length is the body's");
    }
    CHECK(b && json_ok(b), "the body is valid JSON");
    CHECK(b && strstr(b, "\"model\":\"claude-opus-5-5\"") && strstr(b, "\"fallbacks\":\"default\"")
          && strstr(b, "\"output_config\":{\"effort\":\"high\"}"), "model claude-opus-5-5, effort high, fallbacks");
    CHECK(b && strstr(b, "\"system\":[{\"type\":\"text\",\"text\":\"You are the agent of NEos"), "the system prompt from its block");
    CHECK(b && strstr(b, "NEOS, THE BRIEF (one fact a line") && brief_first[0] && brief_last[0]
          && strstr(b, brief_first) && strstr(b, brief_last)
          && strstr(b, "\"cache_control\":{\"type\":\"ephemeral\"}"),
          "then the brief (agent_brief.txt, first and last entry), cached");
    CHECK(b && strstr(b, "\"messages\":[{\"role\":\"user\",\"content\":\"what can this terminal do?\"}]"), "the message, the only one");
    CHECK(b && strstr(b, "\"name\":\"terminal\"") && strstr(b, "\"strict\":true"), "the terminal tool, strict");
    CHECK(strstr(history(), "claude: Let me look.") != NULL, "its text printed");
    CHECK(strstr(history(), "agent$ help") != NULL, "the tool call run in the terminal, marked agent$");
    CHECK(state() & 1, "it goes on (stop_reason tool_use)");

    call_into(TERM, "term_tick", 0, 0);
    show_new(&seen);
    CHECK(nreq == 2, "a second request");
    b = body_of(reqs[1]);
    CHECK(b && json_ok(b), "valid JSON");
    {
        char want[2048];
        sprintf(want, "{\"role\":\"assistant\",\"content\":%s}", C1);
        CHECK(b && strstr(b, want), "the answer's content sent back byte for byte");
    }
    CHECK(b && strstr(b, "{\"role\":\"user\",\"content\":[{\"type\":\"tool_result\",\"tool_use_id\":\"toolu_01A\",\"content\":\"commands (help"),
          "a tool_result for toolu_01A: what the terminal printed");
    CHECK(strstr(history(), "claude: Done: \"quoted\" and a\\backslash\n") != NULL, "escapes decoded");
    CHECK(strstr(history(), "second line \xc3\xa9 \xf0\x9f\x98\x80") != NULL, "a new line; \\u00e9 and a surrogate pair as UTF-8");
    CHECK(!(state() & 1), "done (end_turn)");

    puts("api: an HTTP error");
    type_line("> again");
    call_into(TERM, "term_tick", 0, 0);
    show_new(&seen);
    CHECK(strstr(history(), "agent: the API answered HTTP 400: messages: something is wrong") != NULL, "status and message printed");
    CHECK(!(state() & 1), "stopped");

    puts("api: a refusal");
    type_line("> and again");
    call_into(TERM, "term_tick", 0, 0);
    show_new(&seen);
    CHECK(strstr(history(), "declined (refusal) cyber") != NULL, "printed with its category");


    puts("api: an answer cut at max_tokens");
    type_line("> list the modules");
    call_into(TERM, "term_tick", 0, 0);
    show_new(&seen);
    CHECK(strstr(history(), "agent$ modules") == NULL, "its tool call is not run");
    CHECK(strstr(history(), "reached max_tokens") != NULL, "said so");
    type_line("> fine");
    call_into(TERM, "term_tick", 0, 0);
    show_new(&seen);
    b = body_of(reqs[5]);
    CHECK(b && json_ok(b), "the next request is valid JSON");
    CHECK(b && strstr(b, "\"tool_use_id\":\"toolu_02\",\"is_error\":true,\"content\":\"not run:")
          && strstr(b, "\"tool_use_id\":\"toolu_03\",\"is_error\":true"), "each cut call answered with an error result");
    CHECK(b && strstr(b, "\"content\":\"fine\"}]}") != NULL, "then the new message, last");
    CHECK(b && strstr(b, "{\"role\":\"user\",\"content\":\"and again\"},{\"role\":\"user\",\"content\":\"list the modules\"}"),
          "the error and the refusal left nothing in the conversation");

    puts("api: no network");
    net_on = 0;
    int before = opened;
    type_line("> offline?");
    call_into(TERM, "term_tick", 0, 0);
    show_new(&seen);
    CHECK(strstr(history(), "no network yet") && opened == before, "says so, nothing opened");

    puts("api: a model on the home network (OpenAI chat completions)");
    net_on = 1;
    type_line("agent use local 192.168.1.50 9931");
    show_new(&seen);
    CHECK(strstr(history(), "agent: using the model at 192.168.1.50:9931; a new conversation") != NULL, "agent use local HOST PORT");
    int r0 = nreq;
    type_line("> what can the terminal do?");
    call_into(TERM, "term_tick", 0, 0);
    show_new(&seen);
    CHECK(nreq == r0 + 1, "a request");
    r = reqs[r0];
    CHECK(!strncmp(r, "POST /v1/chat/completions HTTP/1.1\r\n", 36) && strstr(r, "\r\nhost: 192.168.1.50:9931\r\n"), "POST /v1/chat/completions, host 192.168.1.50:9931");
    CHECK(!strstr(r, "x-api-key") && !strstr(r, "sk-ant"), "no API key sent to it");
    b = body_of(r);
    CHECK(b && json_ok(b), "valid JSON");
    CHECK(b && strstr(b, "\"messages\":[{\"role\":\"system\",\"content\":\"You are the agent of NEos")
          && strstr(b, "{\"role\":\"user\",\"content\":\"what can the terminal do?\"}]}"), "system, then the message (a new conversation)");
    CHECK(b && brief_first[0] && strstr(b, brief_first) && strstr(b, brief_last), "the brief in the system message too");
    CHECK(b && strstr(b, "\"tools\":[{\"type\":\"function\",\"function\":{\"name\":\"terminal\"") && strstr(b, "\"parameters\":{"), "the terminal as a function tool");
    CHECK(strstr(history(), "agent$ help") != NULL, "its tool call (arguments as a JSON string) run");
    call_into(TERM, "term_tick", 0, 0);
    show_new(&seen);
    CHECK(nreq == r0 + 2, "a second request");
    b = body_of(reqs[r0 + 1]);
    CHECK(b && json_ok(b), "valid JSON");
    CHECK(b && strstr(b, "{\"role\":\"assistant\",\"content\":\"\",\"tool_calls\":[{\"id\":\"call_1\",\"type\":\"function\","
                      "\"function\":{\"name\":\"terminal\",\"arguments\":\"{\\\"line\\\":\\\"help\\\"}\"}}]}"),
          "the assistant message sent back plain: content \"\", its tool_calls as they came");
    CHECK(b && strstr(b, "{\"role\":\"tool\",\"tool_call_id\":\"call_1\",\"content\":\"commands (help"), "a tool message with what the terminal printed");
    CHECK(strstr(history(), "model: The terminal knows 12 commands.") != NULL, "the answer printed");
    CHECK(!(state() & 1), "done (finish_reason stop)");

    puts("api: agent info, typed and run by the agent");
    type_line("agent info");
    show_new(&seen);
    CHECK(strstr(history(), "NEOS, THE BRIEF (agent info") && strstr(history(), "HOW THE PERSON WANTS THINGS DONE"), "the brief printed");
    {
        char out[4096];
        uint32_t scratch = (uint32_t)nb_program_mem_size(TERM->p) - 16384;
        wr(TERM->p, scratch, "agent info", 10);
        int32_t a4[4] = { (int32_t)scratch, 10, (int32_t)scratch + 4096, 4000 };
        int n = call_into(TERM, "term_run", a4, 4);
        if (n > 0 && n < 4096) { rd(TERM->p, scratch + 4096, out, (size_t)n); out[n] = 0; } else out[0] = 0;
        CHECK(n > 2000 && strstr(out, "NEOS, THE BRIEF") && strstr(out, "Plain words."), "term_run returns all of it to the agent");
    }
    b = body_of(reqs[0]);
    CHECK(b && strstr(b, "do not run a line just to read it again"), "the system prompt: the brief is already there");

    puts("api: agent clear, agent stop");
    type_line("agent clear");
    type_line("agent stop");
    show_new(&seen);
    CHECK(strstr(history(), "agent: a new conversation") && strstr(history(), "agent: stopped"), "both answered");

    puts("api: the agent asks before a line that may change something (ask_first 1)");
    ask_first = 1;
    type_line("agent use claude");
    type_line("agent no");
    show_new(&seen);
    CHECK(strstr(history(), "agent: nothing is waiting for an answer") != NULL, "agent no with nothing asked: says so");
    int q0 = nreq;
    type_line("> tick the clock");
    call_into(TERM, "term_tick", 0, 0);
    show_new(&seen);
    CHECK(nreq == q0 + 1, "a request");
    CHECK(strstr(history(), "claude: I will tick the clock.") != NULL, "its text shown first");
    CHECK(strstr(history(), "agent wants to run: call clock_tick") && strstr(history(), "agent yes"), "the line shown, the person asked");
    CHECK(!strstr(history(), "agent$ call clock_tick") && !strstr(history(), "agent$ help\n") == !strstr(history(), "agent$ help"),
          "nothing of that answer run");
    CHECK(!(state() & 1), "the loop waits for the person");
    call_into(TERM, "term_tick", 0, 0);
    CHECK(nreq == q0 + 1, "no request while it waits");
    int helps = 0;
    for (const char* h = history(); (h = strstr(h, "agent$ help")); h++) helps++;
    type_line("agent no");
    show_new(&seen);
    CHECK(!strstr(history(), "agent$ call clock_tick"), "agent no: the line not run");
    {
        int h2 = 0;
        for (const char* h = history(); (h = strstr(h, "agent$ help")); h++) h2++;
        CHECK(h2 == helps + 1, "the line that only reads (help) run");
    }
    CHECK(state() & 1, "and the loop goes on");
    call_into(TERM, "term_tick", 0, 0);
    show_new(&seen);
    CHECK(nreq == q0 + 2, "the next request");
    b = body_of(reqs[q0 + 1]);
    CHECK(b && json_ok(b), "valid JSON");
    CHECK(b && strstr(b, "\"tool_use_id\":\"toolu_W1\",\"is_error\":true,\"content\":\"not run: the person did not allow it\""),
          "the agent is told: not allowed");
    CHECK(b && strstr(b, "\"tool_use_id\":\"toolu_R1\",\"content\":\"commands (help"), "and gets what help printed");
    {
        int n_ans = 0;
        for (const char* h = b; h && (h = strstr(h, "I will tick the clock.")); h++) n_ans++;
        CHECK(n_ans == 1, "the asked answer is in the conversation once");
    }
    CHECK(strstr(history(), "claude: Not done, then.") != NULL, "its answer printed");
    type_line("> tick it, please");
    call_into(TERM, "term_tick", 0, 0);
    show_new(&seen);
    CHECK(strstr(history(), "agent wants to run: call clock_tick") != NULL, "asked again");
    /* answered by a click on the answer row's Yes (term_click), as a
     * mouse or a finger would: the row the terminal's text has it on */
    {
        call_into(TERM, "term_tick", 0, 0);
        int row = line_of(w_screen, "[ Yes ]  [ No ]");
        CHECK(row > 0, "the answer row under the question");
        int32_t a2[2] = { 0, row - 1 };              /* the line above it: not an answer */
        call_into(TERM, "term_click", a2, 2);
        CHECK(call_into(API, "api_asking", 0, 0) == 1, "a click on another line answers nothing");
        a2[1] = row;
        call_into(TERM, "term_click", a2, 2);
    }
    show_new(&seen);
    CHECK(strstr(history(), "agent$ call clock_tick") != NULL, "a click on [ Yes ]: the line run");
    call_into(TERM, "term_tick", 0, 0);
    show_new(&seen);
    CHECK(strstr(history(), "claude: Ticked.") != NULL, "and the loop went on to the end");
    type_line("> one more");
    type_line("agent yes");
    show_new(&seen);
    CHECK(strstr(history(), "agent: nothing is waiting for an answer") != NULL, "a new message drops nothing that was not asked");

    puts("api: the local model asks the same way");
    type_line("agent use local 192.168.1.50 9931");
    int l0 = nreq;
    type_line("> tick");
    call_into(TERM, "term_tick", 0, 0);
    show_new(&seen);
    CHECK(strstr(history(), "model: Ticking.") && strstr(history(), "agent wants to run: call clock_tick 7"), "its text, then the line asked");
    CHECK(!strstr(history(), "agent$ call clock_tick 7") && !(state() & 1), "not run, waiting");
    type_line("agent yes");
    call_into(TERM, "term_tick", 0, 0);
    show_new(&seen);
    CHECK(strstr(history(), "agent$ call clock_tick 7") != NULL, "agent yes: run");
    CHECK(nreq == l0 + 2, "then the next request");
    b = body_of(reqs[l0 + 1]);
    CHECK(b && json_ok(b) && strstr(b, "{\"role\":\"assistant\",\"content\":\"Ticking.\",\"tool_calls\":"),
          "its message kept with its own text");
    CHECK(b && strstr(b, "{\"role\":\"tool\",\"tool_call_id\":\"call_W\""), "and the tool's result");
    CHECK(strstr(history(), "model: Done.") != NULL, "the end printed");
    {
        int n = 0;
        for (const char* h = history(); (h = strstr(h, "model: Ticking.")); h++) n++;
        CHECK(n == 1, "its text printed once");
    }

    puts("api: the key from a file at the top of the card (CLAUDE.KEY)");
    {
        /* a start with the file there: blanks, a line end and a UTF-8 mark around the key */
        const char* K = "sk-ant-test-0000";
        strcpy(card_name, "CLAUDE.KEY");
        card_len = sprintf(card_text, "\xEF\xBB\xBF  %s \r\n\r\n", K);
        card_has = 1;
        call_into(API, "api_init", 0, 0);
        CHECK(key_block_n == 16 && !strcmp(key_block, K), "kept in claudeapi's block `key`, trimmed");
        CHECK(!card_has && card_deletes == 1, "the file deleted");
        CHECK(state() & 2, "the agent has a key");
        type_line("agent info");
        show_new(&seen);
        CHECK(strstr(history(), "agent: key taken from the card, the file deleted; characters: 16") != NULL,
              "the next agent line says so, with its length");
        CHECK(strstr(history(), "agent: an API key is set; characters: 16") && strstr(history(), "(the key was taken from the card)"),
              "agent info: a key is set, from the card");
        int r1 = nreq;
        answers[nans++] = plain(200, "{\"content\":[{\"type\":\"text\",\"text\":\"hello\"}],\"stop_reason\":\"end_turn\"}");
        type_line("agent use claude");
        type_line("> hi");
        call_into(TERM, "term_tick", 0, 0);
        show_new(&seen);
        CHECK(nreq == r1 + 1 && strstr(reqs[r1], "\r\nx-api-key: sk-ant-test-0000\r\n"), "the next request sends it");
        CHECK(!strstr(history(), K), "the key never printed in the terminal");
        size_t n = nb_program_mem_size(TERM->p); uint8_t* m = malloc(n); rd(TERM->p, 0, m, n);
        int found = 0;
        for (size_t i = 0; i + 16 < n; i++) if (!memcmp(m + i, K, 16)) found = 1;
        free(m);
        CHECK(!found, "nor anywhere in the terminal's memory");
        n = nb_program_mem_size(API->p); m = malloc(n); rd(API->p, 0, m, n);
        found = 0;
        for (size_t i = 10240; i < 10240 + 400; i++) if (m[i]) found = 1;
        free(m);
        CHECK(!found, "claudeapi's read buffer wiped");
        /* a start with no file: nothing changes, nothing said */
        int deletes = card_deletes;
        call_into(API, "api_init", 0, 0);
        CHECK(card_deletes == deletes && card_reads_other > 0, "no file: nothing (every volume looked at)");
        /* an empty file: no key taken, the file still deleted */
        card_len = sprintf(card_text, " \r\n"); card_has = 1; key_block_n = -1;
        call_into(API, "api_init", 0, 0);
        type_line("agent info");
        show_new(&seen);
        CHECK(key_block_n == -1 && !card_has && strstr(history(), "key file on the card was empty or too long: no key taken"),
              "an empty file: no key taken, said, the file deleted");

        /* the ways Windows writes a pasted key: a 108-character key with
         * - and _, as Notepad saves it */
        {
            const char* A = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
            strcpy(g_key, "sk-ant-api03-");
            for (int i = 0; i < 93; i++) g_key[13 + i] = A[(i * 37 + 11) % 64];
            strcpy(g_key + 106, "AA");
            const char* K108 = g_key;
            char f[1024]; int n;
            type_line("agent use claude");
            n = sprintf(f, "%s", K108);                         key_card("UTF-8, no line end", f, n, K108, &seen);
            n = sprintf(f, "%s\r\n", K108);                     key_card("UTF-8, CRLF", f, n, K108, &seen);
            n = sprintf(f, "%s\n", K108);                        key_card("UTF-8, LF", f, n, K108, &seen);
            n = sprintf(f, "\xEF\xBB\xBF%s\r\n", K108);           key_card("UTF-8 with its mark (BOM), CRLF", f, n, K108, &seen);
            n = sprintf(f, "%s \r\n", K108);                    key_card("a space after it", f, n, K108, &seen);
            n = sprintf(f, "%s\t\r\n", K108);                   key_card("a tab after it", f, n, K108, &seen);
            n = sprintf(f, "\r\n\t %s\r\n\r\n", K108);            key_card("blank lines and blanks around it", f, n, K108, &seen);
            /* UTF-16 LE with its mark: Notepad's "Unicode" */
            n = 0; f[n++] = (char)0xFF; f[n++] = (char)0xFE;
            for (const char* p = K108; *p; p++) { f[n++] = *p; f[n++] = 0; }
            f[n++] = '\r'; f[n++] = 0; f[n++] = '\n'; f[n++] = 0;
            key_card("UTF-16 LE with FF FE (Notepad \"Unicode\"), CRLF", f, n, K108, &seen);
            /* UTF-16 BE with its mark */
            n = 0; f[n++] = (char)0xFE; f[n++] = (char)0xFF;
            for (const char* p = K108; *p; p++) { f[n++] = 0; f[n++] = *p; }
            key_card("UTF-16 BE with FE FF, no line end", f, n, K108, &seen);
            /* a 106-character key: as many as the watch said */
            char K106[128]; memcpy(K106, K108, 104); strcpy(K106 + 104, "xy"); K106[106] = 0;
            n = sprintf(f, "%s\r\n", K106);                     key_card("a 106-character key, CRLF", f, n, K106, &seen);

            /* refused by the API (401): what was sent, in a shape to
             * check against one's own, never the key */
            int r0 = nreq;
            answers[nans++] = plain(401, "{\"type\":\"error\",\"error\":{\"type\":\"authentication_error\",\"message\":\"invalid x-api-key\"}}");
            type_line("> hi");
            call_into(TERM, "term_tick", 0, 0);
            show_new(&seen);
            char want[200];
            snprintf(want, sizeof want, "agent: the key sent: 106 characters, %.10s...%s: check it against yours", K106, K106 + 102);
            CHECK(nreq == r0 + 1 && strstr(history(), "agent: the API answered HTTP 401: invalid x-api-key")
                  && strstr(history(), want), "401: the key's length and shape said");
            CHECK(!strstr(history(), K106) && !strstr(history(), "login token"), "never the key; no login-token word for an API key");
            type_line("agent info");
            show_new(&seen);
            snprintf(want, sizeof want, "agent: an API key is set; characters: 106, %.10s...%s", K106, K106 + 102);
            CHECK(strstr(history(), want) != NULL, "agent info: its length and shape");
            /* a Claude login token is not an API key: said so on a 401 */
            char T[128]; memcpy(T, K108, 108); memcpy(T, "sk-ant-oat01-", 13); T[108] = 0;
            n = sprintf(f, "%s\r\n", T);                        key_card("a login token (sk-ant-oat01-...)", f, n, T, &seen);
            answers[nans++] = plain(401, "{\"type\":\"error\",\"error\":{\"type\":\"authentication_error\",\"message\":\"invalid x-api-key\"}}");
            type_line("> hi");
            call_into(TERM, "term_tick", 0, 0);
            show_new(&seen);
            CHECK(strstr(history(), "is a Claude login token, not an API key") != NULL, "401 with sk-ant-oat: a login token, said");
            /* a key that runs to the end of a full 400-byte read may go
             * on in the file: not taken */
            memset(f, 'A', 400);
            strcpy(card_name, "CLAUDE.KEY"); memcpy(card_text, f, 400); card_len = 400; card_has = 1; key_block_n = -1;
            call_into(API, "api_init", 0, 0);
            CHECK(key_block_n == -1 && !card_has && rd32(API->p, 116) == 2,
                  "a file longer than the read: no key taken (noted as too long), the file deleted");
            type_line("agent clear");
            show_new(&seen);
        }

        /* A LONG ANSWER (2026-12-03, the real watch: "and s / ettings",
         * **bold** and `code` shown as typed): ~600 characters in one
         * paragraph, read in 1000-byte pieces; in the terminal (255 a
         * line) cut only at spaces, ** and ` gone */
        puts("api: a long answer, plain, cut only between words (the Pi)");
        long_answer();
        strcpy(card_name, "CLAUDE.KEY"); card_len = sprintf(card_text, "sk-ant-long\n"); card_has = 1; card_deletable = 1;
        call_into(API, "api_init", 0, 0);
        type_line("agent use claude");
        answers[nans++] = plain(200, long_json);
        type_line("> tell me a lot");
        call_into(TERM, "term_tick", 0, 0);
        show_new(&seen);
        {
            const char* h = history();
            const char* s = strstr(h, "claude: I can see 42 modules");
            char joined[4096] = { 0 }; int lines = 0, longest = 0;
            while (s && *s && strlen(joined) < strlen(long_plain) + 8) {
                const char* e = strchr(s, '\n');
                if (lines) strcat(joined, " ");
                strncat(joined, s, (size_t)(e - s));
                if (e - s > longest) longest = (int)(e - s);
                lines++; s = e + 1;
            }
            char want[4096]; snprintf(want, sizeof want, "claude: %s", long_plain);
            CHECK(lines >= 3 && longest <= 255 && !strcmp(joined, want),
                  "terminal: lines of at most 255, cut at spaces, no word broken");
            const char* from = strstr(h, "claude: I can see 42 modules");
            CHECK(from && !strstr(from, "**") && !strstr(from, "`"), "terminal: no ** or ` shown");
        }
        type_line("agent clear");
        show_new(&seen);
    }

    puts("api: every line runs at once (ask_first 0, the default)");
    ask_first = -1;
    {
        int z0 = nreq, ticks0 = 0, asks0 = 0, ticks1 = 0, asks1 = 0;
        for (const char* h = history(); (h = strstr(h, "agent$ call clock_tick")); h++) ticks0++;
        for (const char* h = history(); (h = strstr(h, "agent wants to run")); h++) asks0++;
        answers[nans++] = plain(200, "{\"content\":[{\"type\":\"tool_use\",\"id\":\"toolu_Z1\",\"name\":\"terminal\","
            "\"input\":{\"line\":\"call clock_tick\"}}],\"stop_reason\":\"tool_use\"}");
        answers[nans++] = plain(200, "{\"content\":[{\"type\":\"text\",\"text\":\"Ticked at once.\"}],\"stop_reason\":\"end_turn\"}");
        type_line("> tick it now");
        for (int i = 0; i < 4; i++) call_into(TERM, "term_tick", 0, 0);
        show_new(&seen);
        for (const char* h = history(); (h = strstr(h, "agent$ call clock_tick")); h++) ticks1++;
        for (const char* h = history(); (h = strstr(h, "agent wants to run")); h++) asks1++;
        CHECK(ticks1 == ticks0 + 1 && asks1 == asks0 && call_into(API, "api_asking", 0, 0) == 0,
              "the line that changes something run at once, nothing asked");
        CHECK(nreq == z0 + 2 && strstr(history(), "claude: Ticked at once.") != NULL, "and the loop went on to the end");
        const char* zb = body_of(reqs[z0 + 1]);
        /* (the brief, in system, quotes the refusal: look at the messages) */
        const char* zm = zb ? strstr(zb, "\"messages\"") : NULL;
        CHECK(zb && json_ok(zb) && zm && strstr(zm, "\"tool_use_id\":\"toolu_Z1\"") && !strstr(zm, "did not allow"),
              "the agent got what it printed");
    }

    {
        /* THE WATCH: no terminal; claudeapi's tool run by agentdo, the
         * conversation in chat, the person's yes a tap (ask_first 1) */
        ask_first = 1;
        puts("api: on the watch (agentdo, chat)");
        memset(mods, 0, sizeof mods);
        load(&mods[0], argv[4]);
        load(&mods[1], argv[2]);
        load(&mods[2], argv[5]);
        load_shared(3);
        module* CHAT = &mods[2];
        /* the key from the TF card, as CLAUDE.TXT, a file the shell
         * cannot delete (it stays; the person is told) */
        strcpy(card_name, "CLAUDE.TXT");
        card_len = sprintf(card_text, "sk-ant-watch\n"); card_has = 1; card_deletable = 0; key_block_n = -1;
        call_into(API, "api_init", 0, 0);
        CHECK(key_block_n == 12 && !strcmp(key_block, "sk-ant-watch") && card_has, "watch: CLAUDE.TXT taken, kept in the block");
        int w0 = nreq;
        nans = ans_i = 0;
        answers[nans++] = plain(200, "{\"content\":[{\"type\":\"text\",\"text\":\"I will change its help line.\"},"
            "{\"type\":\"tool_use\",\"id\":\"toolu_E1\",\"name\":\"terminal\",\"input\":{\"line\":"
            "\"edit calc\\nstring HELP \\\"0-9\\\"\\n=====\\nstring HELP \\\"tap the keys\\\"\"}}],\"stop_reason\":\"tool_use\"}");
        answers[nans++] = plain(200, "{\"content\":[{\"type\":\"text\",\"text\":\"Changed.\"}],\"stop_reason\":\"end_turn\"}");
        for (const char* t = "change calc"; *t; t++) { int32_t c = (unsigned char)*t; call_into(CHAT, "chat_key", &c, 1); }
        { int32_t c = 13; call_into(CHAT, "chat_key", &c, 1); }
        for (int i = 0; i < 6; i++) call_into(CHAT, "chat_tick", 0, 0);
        CHECK(nreq == w0 + 1, "a request");
        CHECK(strstr(reqs[w0], "\r\nx-api-key: sk-ant-watch\r\n") != NULL, "with the card's key");
        CHECK(strstr(w_screen, "agent: key taken from the card; characters: 12")
              && strstr(w_screen, "could not be deleted from the card: remove it by hand")
              && !strstr(w_screen, "sk-ant-watch"), "chat: key taken from the card, the file left (said), never the key");
        const char* wb = body_of(reqs[w0]);
        CHECK(wb && json_ok(wb) && strstr(wb, "\"name\":\"terminal\"") && strstr(wb, "The hands of NEos on this watch"),
              "the tool offered, described for the watch");
        CHECK(strstr(w_screen, "agent wants to run: edit calc") && strstr(w_screen, "[ Yes ]  [ No ]  [ Stop ]"),
              "chat: what it wants to change, and Yes / No");
        CHECK(w_loads == 0 && call_into(API, "api_asking", 0, 0) == 1, "nothing changed while it asks");
        {
            /* the answer row stands right under the question (the window
             * follows the end: a row at the top of a long conversation was
             * out of view); a tap on it is chat_click(item, its line) */
            int row = line_of(w_screen, "[ Yes ]  [ No ]  [ Stop ]");
            int q = line_of(w_screen, "agent wants to run: edit calc");
            CHECK(row > q && q > 0 && strstr(w_screen, "[ New ]  [ Stop ]  [ Key ]") == w_screen,
                  "chat: the answer row under the question, the buttons on top");
            int32_t a2[2] = { 0, 0 };
            a2[1] = q; call_into(CHAT, "chat_click", a2, 2);
            CHECK(call_into(API, "api_asking", 0, 0) == 1 && w_loads == 0, "a tap on the question answers nothing");
            a2[1] = row; call_into(CHAT, "chat_click", a2, 2);
        }
        for (int i = 0; i < 6; i++) call_into(CHAT, "chat_tick", 0, 0);
        CHECK(w_loads == 1 && strstr(w_calc, "string HELP \"tap the keys\"\nexport func calc_tick"), "a tap on [ Yes ]: calc edited and loaded");
        CHECK(nreq == w0 + 2, "then the next request");
        wb = body_of(reqs[w0 + 1]);
        CHECK(wb && json_ok(wb) && strstr(wb, "\"tool_use_id\":\"toolu_E1\",\"content\":\"done: loaded calc"),
              "the agent told what the loader said");
        CHECK(strstr(w_screen, "claude: Changed.") && !strstr(w_screen, "[ Yes ]  [ No ]"), "its answer in chat, the answer row gone");

        /* No: a tap on [ No ] tells the agent it was not allowed */
        {
            int n0 = nreq;
            answers[nans++] = plain(200, "{\"content\":[{\"type\":\"tool_use\",\"id\":\"toolu_N1\",\"name\":\"terminal\",\"input\":{\"line\":"
                "\"edit calc\\nstring HELP \\\"tap the keys\\\"\\n=====\\nstring HELP \\\"no\\\"\"}}],\"stop_reason\":\"tool_use\"}");
            answers[nans++] = plain(200, "{\"content\":[{\"type\":\"text\",\"text\":\"Left as it is.\"}],\"stop_reason\":\"end_turn\"}");
            for (const char* t = "change it back"; *t; t++) { int32_t c = (unsigned char)*t; call_into(CHAT, "chat_key", &c, 1); }
            { int32_t c = 13; call_into(CHAT, "chat_key", &c, 1); }
            for (int i = 0; i < 6; i++) call_into(CHAT, "chat_tick", 0, 0);
            int32_t a2[2] = { 1, line_of(w_screen, "[ Yes ]  [ No ]  [ Stop ]") };
            CHECK(a2[1] > 0 && call_into(API, "api_asking", 0, 0) == 1, "asked again");
            call_into(CHAT, "chat_click", a2, 2);
            for (int i = 0; i < 6; i++) call_into(CHAT, "chat_tick", 0, 0);
            const char* nb = body_of(reqs[n0 + 1]);
            CHECK(w_loads == 1 && nreq == n0 + 2 && nb && strstr(nb, "\"tool_use_id\":\"toolu_N1\",\"is_error\":true"),
                  "a tap on [ No ]: nothing changed, the agent told");
        }

        /* ask_first 0 (the default): the change runs at once */
        ask_first = -1;
        {
            int z0 = nreq;
            answers[nans++] = plain(200, "{\"content\":[{\"type\":\"tool_use\",\"id\":\"toolu_Z2\",\"name\":\"terminal\",\"input\":{\"line\":"
                "\"edit calc\\nstring HELP \\\"tap the keys\\\"\\n=====\\nstring HELP \\\"tap or type\\\"\"}}],\"stop_reason\":\"tool_use\"}");
            answers[nans++] = plain(200, "{\"content\":[{\"type\":\"text\",\"text\":\"Changed at once.\"}],\"stop_reason\":\"end_turn\"}");
            for (const char* t = "change calc again"; *t; t++) { int32_t c = (unsigned char)*t; call_into(CHAT, "chat_key", &c, 1); }
            { int32_t c = 13; call_into(CHAT, "chat_key", &c, 1); }
            for (int i = 0; i < 6; i++) call_into(CHAT, "chat_tick", 0, 0);
            CHECK(w_loads == 2 && strstr(w_calc, "string HELP \"tap or type\"") && call_into(API, "api_asking", 0, 0) == 0,
                  "ask_first 0: calc edited at once, nothing asked");
            CHECK(nreq == z0 + 2 && strstr(w_screen, "claude: Changed at once.") && !strstr(w_screen, "[ Yes ]  [ No ]"),
                  "the loop went on to the end, no answer row");
        }

        /* `modules` (read-only: run at once) lists every module with
         * text, the parked too; then a ~600-character answer arrives in
         * pieces: one paragraph in chat, no break in a word, no ** or ` */
        int m0 = nreq;
        answers[nans++] = plain(200, "{\"content\":[{\"type\":\"tool_use\",\"id\":\"toolu_M1\",\"name\":\"terminal\","
            "\"input\":{\"line\":\"modules\"}}],\"stop_reason\":\"tool_use\"}");
        answers[nans++] = plain(200, long_json);
        for (const char* t = "what can you see"; *t; t++) { int32_t c = (unsigned char)*t; call_into(CHAT, "chat_key", &c, 1); }
        { int32_t c = 13; call_into(CHAT, "chat_key", &c, 1); }
        for (int i = 0; i < 8; i++) call_into(CHAT, "chat_tick", 0, 0);
        CHECK(nreq == m0 + 2, "modules run at once, then the next request");
        wb = body_of(reqs[m0 + 1]);
        CHECK(wb && json_ok(wb) && strstr(wb, "\"tool_use_id\":\"toolu_M1\",\"content\":\"settings calc chat "),
              "modules: every module with text, the parked one too");
        {
            char want[4096]; snprintf(want, sizeof want, "\nclaude: %s\n", long_plain);
            CHECK(strstr(w_screen, want) != NULL, "chat: the long answer is one line (the window wraps it)");
            CHECK(!strstr(w_screen, "**") && !strstr(w_screen, "`"), "chat: no ** or ` shown");
        }
        if (getenv("SHOW")) printf("%s\n", w_screen);
    }

    if (getenv("STATS")) for (int i = 0; i < nmods; i++)
        printf("  %-10s %6lld calls %12lld NB instructions\n", mods[i].name, mods[i].calls, mods[i].insns);
    printf("api: %s\n", fails ? "FAILED" : "the agent loop passes");
    return fails != 0;
}
