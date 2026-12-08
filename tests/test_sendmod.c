/* test_sendmod.c: a module sent from the Pi's send module (send.nb) to the
 * watch's receive window (receive.nb), both in the real parser and
 * interpreter, with crypto.nb doing the HMACs. No network and no watch.
 *
 * A small stand-in for the kernel joins the modules: a call to a function
 * another module exports goes to that module, `buf`, `out` and `str`
 * arguments copied into the callee's memory and back as the kernel's
 * bridge does. The network is played here: the Pi's host_tcp_* and the
 * watch's net_* (espnet) are the two ends of one connection, and each
 * time send waits (ip_pump) the receive window ticks once, as the watch's
 * desktop ticks it. The module's text (host_mod_line) is a file given on
 * the command line; host_load_source keeps what the watch would load.
 *
 * Checked: pairing; a module of several pieces arrives byte for byte and
 * is loaded; refused, with nothing loaded: a wrong code, a piece changed
 * on the way, a piece left out, a recorded transfer played again (an old
 * nonce); a module too big for the watch is refused by send itself; a
 * transfer made by tools/sendmod.py (the computer's sender) is loaded
 * too, so the two senders agree on the format.
 *
 * usage: sendtest crypto.nb receive.nb send.nb SAMPLE.nb BIG.nb
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"

static int fails;
#define CHECK(c, msg) do { if (c) printf("  %-62s OK\n", msg); \
    else { printf("  %-62s FAILED\n", msg); fails++; } } while (0)

enum { T_I32, T_BUF, T_OUT, T_STR };
typedef struct { char name[64]; int np, ret, type[8]; } ext;
typedef struct {
    const char* path; const char* name; char* src; nb_program* p;
    ext ex[64]; int nex;
    char exports[64][64]; int nexp;
    char fkey[16][24], fval[16][64]; int nf;      /* its footer, as set */
} module;
static module mods[4];
static int nmods;
#define CRYPTO (&mods[0])
#define RECV (&mods[1])
#define SEND (&mods[2])

typedef struct { module* m; ext* e; } bind_ctx;

static char* slurp(const char* path, size_t* len) {
    FILE* f = fopen(path, "rb");
    if (!f) { printf("cannot open %s\n", path); exit(1); }
    char* s = malloc(1 << 20);
    size_t n = fread(s, 1, (1 << 20) - 1, f); s[n] = 0; fclose(f);
    if (len) *len = n;
    return s;
}
static void rd(nb_program* p, uint32_t a, void* o, size_t n) { size_t g; nb_program_mem_read(p, a, o, n, &g); }
static void wr(nb_program* p, uint32_t a, const void* s, size_t n) { nb_program_mem_write(p, a, s, n); }
static void rds(nb_program* p, uint32_t a, char* o, size_t max) { rd(p, a, o, max - 1); o[max - 1] = 0; }

static void parse_meta(module* m) {
    for (const char* l = m->src; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) {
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
static module* by_name(const char* n) {
    for (int i = 0; i < nmods; i++) if (!strcmp(mods[i].name, n)) return &mods[i];
    return NULL;
}
static const char* foot_get(module* m, const char* k) {
    for (int i = 0; i < m->nf; i++) if (!strcmp(m->fkey[i], k)) return m->fval[i];
    return NULL;
}
static void foot_set(module* m, const char* k, const char* v) {
    int i = 0;
    while (i < m->nf && strcmp(m->fkey[i], k)) i++;
    if (i == m->nf) m->nf++;
    snprintf(m->fkey[i], sizeof m->fkey[i], "%s", k);
    snprintf(m->fval[i], sizeof m->fval[i], "%s", v);
}

/* ── the connection, played here ── */
static uint8_t s2r[1 << 17]; static int s2r_n, s2r_at;    /* Pi -> watch */
static uint8_t r2s[4096]; static int r2s_n, r2s_at;        /* watch -> Pi */
static int pending, linked, recv_closed, send_closed;
static int tamper_at = -1, drop_from = -1, drop_n;          /* changes on the way */
static uint8_t* replay; static int replay_n;               /* sent instead */
static uint8_t wire[1 << 17]; static int wire_n;           /* what send wrote */
static int32_t now_ms = 1000;
static unsigned rnd = 12345;

static char* sample; static size_t sample_n;   /* the module's text (host_mod_line) */
static char loaded[1 << 17]; static int loaded_n, n_loaded;
static char screen[2048];
static char keyblk[256], keymod[64];

static int call_into(module* to, const char* fn, int32_t* args, int n);

static void tick_receive(void) {
    now_ms += 250;
    call_into(RECV, "receive_tick", 0, 0);
}

static int line_of(int i, char* out, int max) {
    const char* p = sample;
    while (i > 0 && p) { p = strchr(p, '\n'); if (p) p++; i--; }
    if (!p || !*p) return -1;
    const char* e = strchr(p, '\n');
    int len = e ? (int)(e - p) : (int)strlen(p);
    if (len > 255) len = 255;               /* as the shell's hs_mod_line */
    if (len > max - 1) len = max - 1;
    memcpy(out, p, (size_t)len); out[len] = 0;
    return len;
}

static int h_bridge(void* u, int32_t* st, int* sp) {
    bind_ctx* c = u;
    ext* e = c->e;
    *sp -= e->np;
    int32_t* a = st + *sp;
    int32_t v = 0;
    nb_program* from = c->m->p;
    char s1[256], s2[256];
    if (!strcmp(e->name, "host_cas10_num")) {
        v = a[3];                                   /* a footer number: its default */
    } else if (!strcmp(e->name, "host_providers")) {
        rds(from, (uint32_t)a[0], s1, 64);
        v = provider(s1) != NULL || !strncmp(s1, "net_", 4) || !strcmp(s1, "ip_state");
    } else if (!strcmp(e->name, "host_cas10_str")) {
        rds(from, (uint32_t)a[0], s1, 64); rds(from, (uint32_t)a[1], s2, 24);
        module* m = by_name(s1);
        const char* val = m ? foot_get(m, s2) : NULL;
        if (!val) v = -1;
        else { v = (int)strlen(val); if (v > a[3] - 1) v = a[3] - 1; wr(from, (uint32_t)a[2], val, (size_t)v); wr(from, (uint32_t)a[2] + (uint32_t)v, "", 1); }
    } else if (!strcmp(e->name, "host_cas10_put")) {
        rds(from, (uint32_t)a[0], s1, 64); rds(from, (uint32_t)a[1], s2, 24);
        char val[64]; rds(from, (uint32_t)a[2], val, 64);
        module* m = by_name(s1);
        if (m) foot_set(m, s2, val);
    } else if (!strcmp(e->name, "host_cas10_set")) {
        rds(from, (uint32_t)a[0], s1, 64); rds(from, (uint32_t)a[1], s2, 24);
        module* m = by_name(s1);
        char val[16]; snprintf(val, sizeof val, "%d", (int)a[2]);
        if (m) foot_set(m, s2, val);
    } else if (!strcmp(e->name, "host_cas10_get")) {
        rds(from, (uint32_t)a[0], s1, 64); rds(from, (uint32_t)a[1], s2, 24);
        module* m = by_name(s1);
        const char* val = m ? foot_get(m, s2) : NULL;
        v = val ? atoi(val) : a[2];
    } else if (!strcmp(e->name, "host_data_write")) {
        rds(from, (uint32_t)a[1], s2, 24);
        if (!strcmp(s2, "key")) {                    /* the Claude key, as receive keeps it */
            rds(from, (uint32_t)a[0], s1, 64);
            int k = a[3] < 255 ? a[3] : 255;
            rd(from, (uint32_t)a[2], keyblk, (size_t)k); keyblk[k] = 0;
            snprintf(keymod, sizeof keymod, "%s", s1);
            v = k;
            if (e->ret) st[(*sp)++] = v;
            return 0;
        }
        int n = a[3] < (int)sizeof screen - 1 ? a[3] : (int)sizeof screen - 1;
        rd(from, (uint32_t)a[2], screen, (size_t)n); screen[n] = 0;
        v = n;
    } else if (!strcmp(e->name, "host_time_ms")) {
        v = now_ms;
    } else if (!strcmp(e->name, "host_print_str")) {
        rds(from, (uint32_t)a[0], s1, 256);
        printf("    | %s\n", s1);
    } else if (!strcmp(e->name, "term_print")) {
    } else if (!strcmp(e->name, "host_random")) {
        rnd = rnd * 1103515245u + 12345u; v = (int32_t)(rnd ^ (rnd >> 16) * 2654435761u);
    } else if (!strcmp(e->name, "host_load_source")) {
        if (a[1] > 0 && a[1] < (int)sizeof loaded) {
            rd(from, (uint32_t)a[0], loaded, (size_t)a[1]); loaded_n = a[1]; n_loaded++;
        }
        v = 0;
    } else if (!strcmp(e->name, "host_load_last")) {
        const char* t = a[0] == 0 ? "sample" : "loaded sample";
        v = (int)strlen(t);
        wr(from, (uint32_t)a[1], t, (size_t)v + 1);
    } else if (!strcmp(e->name, "host_mod_lines")) {
        int n = 0;
        for (const char* p = sample; *p; p++) if (*p == '\n') n++;
        v = n;
    } else if (!strcmp(e->name, "host_mod_line")) {
        char l[256];
        v = line_of(a[1], l, a[3] < 256 ? a[3] : 256);
        if (v >= 0) wr(from, (uint32_t)a[2], l, (size_t)v + 1);
    } else if (!strcmp(e->name, "host_kmod_count") || !strcmp(e->name, "host_kmod_name")) {
        /* the watch's modules and the Pi's (send lists the Pi's apps the
         * watch lacks) */
        static const char* watch[] = { "crypto", "receive", "calc" };
        static const char* pi[] = { "crypto", "receive", "send", "calc", "notes", "paint" };
        int on_watch = from == RECV->p;
        const char** l = on_watch ? watch : pi;
        int n = on_watch ? 3 : 6;
        if (!strcmp(e->name, "host_kmod_count")) v = n;
        else if (a[0] < 0 || a[0] >= n) v = -1;
        else { v = (int)strlen(l[a[0]]); wr(from, (uint32_t)a[1], l[a[0]], (size_t)v + 1); }
    } else if (!strcmp(e->name, "host_cas9_get")) {
        rds(from, (uint32_t)a[0], s1, 64); rds(from, (uint32_t)a[1], s2, 24);
        const char* t = !strcmp(s2, "category") && strcmp(s1, "crypto") ? "app" : NULL;
        v = t ? (int)strlen(t) : -1;
        if (t) wr(from, (uint32_t)a[2], t, (size_t)v + 1);
    } else if (!strcmp(e->name, "ip_state")) {
        v = 1;
    } else if (!strcmp(e->name, "ip_pump")) {
        now_ms += a[0];
        tick_receive();
        v = 1;
    } else if (!strcmp(e->name, "host_tcp_open")) {
        rds(from, (uint32_t)a[0], s1, 64);
        if (strcmp(s1, "10.0.2.15") || a[1] != 7457) v = -3;
        else { pending = 1; linked = 0; s2r_n = s2r_at = r2s_n = r2s_at = 0; wire_n = 0; recv_closed = send_closed = 0; v = 1; }
    } else if (!strcmp(e->name, "host_tcp_state")) {
        v = recv_closed && r2s_at == r2s_n ? 4 : linked ? 3 : 2;
    } else if (!strcmp(e->name, "host_tcp_write")) {
        int n = a[2] > 1000 ? 1000 : a[2];            /* a socket takes part */
        if (send_closed || recv_closed) v = -1;
        else {
            for (int i = 0; i < n; i++) {
                uint8_t b; rd(from, (uint32_t)a[1] + (uint32_t)i, &b, 1);
                wire[wire_n] = b;
                int at = wire_n++;
                if (at == tamper_at) b ^= 1;
                if (drop_from >= 0 && at >= drop_from && at < drop_from + drop_n) continue;
                if (!replay) s2r[s2r_n++] = b;
            }
            v = n;
        }
    } else if (!strcmp(e->name, "host_tcp_read")) {
        int n = r2s_n - r2s_at;
        if (n > a[2]) n = a[2];
        if (n > 0) { wr(from, (uint32_t)a[1], r2s + r2s_at, (size_t)n); r2s_at += n; v = n; }
        else v = recv_closed ? -1 : 0;
    } else if (!strcmp(e->name, "host_tcp_close")) {
        send_closed = 1;
    } else if (!strcmp(e->name, "net_listen")) {
        v = 1;
    } else if (!strcmp(e->name, "net_accept")) {
        if (pending) {
            pending = 0; linked = 1; v = 2;
            if (replay) { memcpy(s2r, replay, (size_t)replay_n); s2r_n = replay_n; }
        } else v = -1;
    } else if (!strcmp(e->name, "net_read")) {
        int n = s2r_n - s2r_at;
        if (n > a[2]) n = a[2];
        if (n > 700) n = 700;                         /* the network gives it in parts */
        if (recv_closed) v = -1;
        else if (n > 0) { wr(from, (uint32_t)a[1], s2r + s2r_at, (size_t)n); s2r_at += n; v = n; }
        else v = send_closed ? -1 : 0;
    } else if (!strcmp(e->name, "net_write")) {
        int n = a[2];
        if (n > 0 && r2s_n + n < (int)sizeof r2s) { rd(from, (uint32_t)a[1], r2s + r2s_n, (size_t)n); r2s_n += n; }
        v = n;
    } else if (!strcmp(e->name, "net_close")) {
        if (a[0] == 2) recv_closed = 1;
    } else if (!strcmp(e->name, "net_addr")) {
        v = 9; wr(from, (uint32_t)a[0], "10.0.2.15", 9);
    } else {
        module* to = provider(e->name);
        if (!to) { printf("  no provider for %s\n", e->name); fails++; }
        else if (to != c->m) {
            /* the kernel's bridge: buffers into the top of the callee's memory */
            uint32_t at = (uint32_t)nb_program_mem_size(to->p) - 16384;
            int32_t args[8]; uint32_t back_to[8] = { 0 }, back_at[8] = { 0 }, back_n[8] = { 0 };
            static uint8_t tmp[4096];
            for (int i = 0; i < e->np; i++) {
                args[i] = a[i];
                if (e->type[i] == T_I32) continue;
                int len = e->type[i] == T_STR ? 0 : a[i + 1];
                if (e->type[i] == T_STR) { rd(from, (uint32_t)a[i], tmp, 255); tmp[255] = 0; len = (int)strlen((char*)tmp) + 1; }
                else { if (len > 4096) len = 4096; if (len < 0) len = 0; if (e->type[i] == T_BUF) rd(from, (uint32_t)a[i], tmp, (size_t)len); }
                if (e->type[i] != T_OUT) wr(to->p, at, tmp, (size_t)len);
                else { back_to[i] = (uint32_t)a[i]; back_at[i] = at; back_n[i] = (uint32_t)len; }
                args[i] = (int32_t)at; at += 4096;
            }
            v = call_into(to, e->name, args, e->np);
            for (int i = 0; i < e->np; i++)
                if (back_n[i]) { rd(to->p, back_at[i], tmp, back_n[i]); wr(from, back_to[i], tmp, back_n[i]); }
        }
    }
    if (e->ret) st[(*sp)++] = v;
    return 0;
}

static int call_into(module* to, const char* fn, int32_t* args, int n) {
    nb_interp_opts o = { 0 }; o.instructions_max = 2000000000;
    nb_interp_result r = nb_interp_call(to->p, fn, args, n, &o);
    if (r.trapped) { printf("  trap in %s: %s\n", fn, o.trap_msg); fails++; }
    return r.value;
}

static void load(module* m, const char* path, const char* name) {
    m->path = path; m->name = name; m->src = slurp(path, NULL);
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

/* a string into the callee's bridge area, as host_call does for `call FN "text"` */
static int32_t str_arg(module* m, const char* s, int slot) {
    uint32_t at = (uint32_t)nb_program_mem_size(m->p) - 16384 + (uint32_t)slot * 256;
    wr(m->p, at, s, strlen(s) + 1);
    return (int32_t)at;
}

static int send_module(const char* name) {
    int32_t a[2] = { str_arg(SEND, name, 0), str_arg(SEND, "10.0.2.15", 1) };
    int r = call_into(SEND, "send_module", a, 2);
    for (int i = 0; i < 8; i++) tick_receive();     /* the window shows the end */
    return r;
}

static int has_screen(const char* s) { return strstr(screen, s) != NULL; }

int main(int argc, char** argv) {
    if (argc < 6) { printf("usage: sendtest crypto.nb receive.nb send.nb SAMPLE.nb BIG.nb\n"); return 2; }
    nmods = 4;
    load(&mods[3], "modules/shell/field.nb", "field");   /* the shared text box */
    load(CRYPTO, argv[1], "crypto");
    load(RECV, argv[2], "receive");
    load(SEND, argv[3], "send");
    sample = slurp(argv[4], &sample_n);
    size_t big_n;
    char* big = slurp(argv[5], &big_n);

    printf("the receive window\n");
    tick_receive();
    const char* code = foot_get(RECV, "code");
    CHECK(code && strlen(code) == 12, "a pairing code made at the first open, kept in the footer");
    CHECK(has_screen("10.0.2.15") && has_screen("waiting"), "the window shows the address and waits");
    char shown[16] = "";
    if (code) snprintf(shown, sizeof shown, "%.4s %.4s %.4s", code, code + 4, code + 8);
    CHECK(code && has_screen(shown), "the code shown in groups of four");

    printf("pairing\n");
    char typed[32];
    snprintf(typed, sizeof typed, "%.4s-%.4s %.4s", code, code + 4, code + 8);
    for (char* p = typed; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32;
    int32_t a1 = str_arg(SEND, typed, 0);
    CHECK(call_into(SEND, "send_pair", &a1, 1) == 0, "send_pair takes it typed in small letters with - and space");
    CHECK(foot_get(SEND, "code") && !strcmp(foot_get(SEND, "code"), code), "send keeps the code in its footer");
    a1 = str_arg(SEND, "ABCD", 0);
    CHECK(call_into(SEND, "send_pair", &a1, 1) == -1, "a code too short is refused");
    a1 = str_arg(SEND, "ABCDEFGHIJKL", 0);
    CHECK(call_into(SEND, "send_pair", &a1, 1) == -1, "a code with I (not in the alphabet) is refused");
    CHECK(!strcmp(foot_get(SEND, "code"), code), "the code kept is still the good one");

    printf("a module of %d bytes (%d pieces)\n", (int)sample_n, (int)(sample_n + 3071) / 3072);
    CHECK(send_module("sample") == 0, "send_module returns 0: the watch said OK");
    CHECK(n_loaded == 1 && loaded_n == (int)sample_n && !memcmp(loaded, sample, sample_n),
          "the watch loaded the text byte for byte");
    CHECK(has_screen("received sample"), "the window says received NAME");
    static uint8_t good[1 << 17]; int good_n = wire_n;
    memcpy(good, wire, (size_t)wire_n);

    printf("refused, nothing loaded\n");
    foot_set(SEND, "code", "23456789ABCD");
    CHECK(send_module("sample") == -1 && n_loaded == 1, "a wrong code");
    CHECK(has_screen("refused: wrong code"), "  the window says so");
    foot_set(SEND, "code", code);
    tamper_at = 3100;
    CHECK(send_module("sample") == -1 && n_loaded == 1, "a byte of the second piece changed on the way");
    tamper_at = -1;
    drop_from = 0; drop_n = 3095;
    CHECK(send_module("sample") == -1 && n_loaded == 1, "the first piece left out");
    drop_from = -1;
    replay = good; replay_n = good_n;
    CHECK(send_module("sample") == -1 && n_loaded == 1, "a recorded transfer played again (an old nonce)");
    replay = NULL;
    CHECK(send_module("sample") == 0 && n_loaded == 2, "and then a good one again");

    printf("asking what the watch has\n");
    {
        int32_t a2 = str_arg(SEND, "10.0.2.15", 0);
        CHECK(call_into(SEND, "send_ask", &a2, 1) == 0, "send_ask: the watch answers with the right code");
        for (int i = 0; i < 4; i++) tick_receive();
        CHECK(has_screen("told the sender"), "  the watch's window says so");
        CHECK(n_loaded == 2, "  nothing loaded by asking");
        foot_set(SEND, "watch", "10.0.2.15");
        call_into(SEND, "send_tick", 0, 0);
        CHECK(strstr(screen, "notes ]") && strstr(screen, "paint ]") && !strstr(screen, "calc ]")
              && !strstr(screen, "receive ]"), "  send lists only what the watch lacks (notes, paint)");
        CHECK(has_screen("2 it has are not shown"), "  and says how many it left out");
        foot_set(SEND, "code", "23456789ABCD");
        CHECK(call_into(SEND, "send_ask", &a2, 1) == -1, "a wrong code: no list");
        foot_set(SEND, "code", code);
    }

    printf("the Claude key, typed on the Pi\n");
    {
        const char* key = "sk-ant-api03-TESTKEY0123456789abcdefghijklmnopqrstuvwxyz-0123456789ABCDEFGHIJ";
        int32_t c2[2] = { 1, 4 };
        call_into(SEND, "send_click", c2, 2);
        for (const char* p = key; *p; p++) { int32_t k = *p; call_into(SEND, "send_key", &k, 1); }
        call_into(SEND, "send_tick", 0, 0);
        CHECK(strstr(screen, "Claude key") && strstr(screen, "******") && !strstr(screen, "TESTKEY"), "typed: shown as stars only");
        size_t wn0 = 0;
        int32_t enter = 13;
        call_into(SEND, "send_key", &enter, 1);
        for (int i = 0; i < 4; i++) tick_receive();
        CHECK(!strcmp(keyblk, key) && !strcmp(keymod, "claudeapi"), "the watch keeps the key in claudeapi's block `key`");
        int seen = 0;
        for (int i = 0; i + 8 < wire_n; i++) if (!memcmp(wire + i, "TESTKEY0", 8)) seen = 1;
        CHECK(!seen && wire_n > 23, "the key never crosses the network in clear");
        (void)wn0;
        call_into(SEND, "send_tick", 0, 0);
        CHECK(!strstr(screen, "******"), "  and Send forgets it once sent");
    }

    printf("too big\n");
    char* keep = sample; size_t keep_n = sample_n;
    sample = big; sample_n = big_n;
    CHECK(send_module("big") == -1 && n_loaded == 2, "more than 64 KB: refused by send, nothing sent");
    sample = keep; sample_n = keep_n;

    printf("tools/sendmod.py's format\n");
    {
        char cmd[512], hello[41];
        /* the nonce the watch would give, then what sendmod.py sends for it */
        pending = 1; linked = 0; s2r_n = s2r_at = r2s_n = r2s_at = 0; recv_closed = send_closed = 0;
        tick_receive();
        for (int i = 0; i < 20; i++) sprintf(hello + 2 * i, "%02x", r2s[i]);
        snprintf(cmd, sizeof cmd, "python3 tools/sendmod.py --frames %s --code %s %s 2>&1", hello + 8, code, argv[4]);
        FILE* f = popen(cmd, "r");
        int n = 0, ch1, ch2;
        while (f && (ch1 = fgetc(f)) != EOF && ch1 != '\n' && (ch2 = fgetc(f)) != EOF) {
            char h[3] = { (char)ch1, (char)ch2, 0 };
            s2r[n++] = (uint8_t)strtol(h, NULL, 16);
        }
        if (f) pclose(f);
        s2r_n = n;
        for (int i = 0; i < 40; i++) tick_receive();
        CHECK(n > (int)sample_n && n_loaded == 3 && loaded_n == (int)sample_n && !memcmp(loaded, sample, sample_n),
              "a transfer made by sendmod.py is loaded");
    }

    printf("%s\n", fails ? "SOME CHECKS FAILED" : "send and receive: all checks pass");
    return fails != 0;
}
