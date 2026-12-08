/* test_http.c: http.nb (NEos's one HTTP module) through the real parser
 * and interpreter, the network played here.
 *
 * The ways out, as on the devices: wifi (ip_state, host_tcp_* for
 * http://, host_tls_* for https://) and the serial relay (https_*). A
 * played server answers each connection with the next canned answer,
 * handed out in small pieces as a socket gives them, and keeps what was
 * sent to it.
 *
 * Checked: the request's head (request line, host with a port only when
 * it is not the usual one, the caller's lines, content-length, connection:
 * close) and a body in pieces; a chunked answer (sizes in hex, an
 * extension, pieces split anywhere) read back exactly, a small max at a
 * time; a body cut at its Content-Length; what has come is given without
 * waiting for more (streaming); redirects (a relative Location, followed
 * for GET, not for POST, at most the footer's `redirects`); the address
 * answered (http_url); errors and their words (no network, not an
 * address, could not connect with the network's own words, no answer in
 * time); links made absolute (http_resolve); a server's side (head end,
 * Content-Length, method, target, a reply's head); the slot wiped at
 * close (a key in the head is gone).
 *
 * usage: httptest modules/shell/http.nb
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

static nb_program* P;
static void rd(uint32_t a, void* o, size_t n) { size_t g; nb_program_mem_read(P, a, o, n, &g); }
static void wr(uint32_t a, const void* s, size_t n) { nb_program_mem_write(P, a, s, n); }
static void rds(uint32_t a, char* o, int max) { rd(a, o, (size_t)max - 1); o[max - 1] = 0; }

/* ── the played network ── */
static int wifi = 1, relay = 1;           /* ip_state's answer; a relay there */
static const char* answers[16]; static int nans, ans_i;
static int ans_pos, ans_open, stall;      /* stall: reads that give nothing before the rest */
static char sent[8][16384]; static int sentn[8], nconn;
static char opened_host[8][64]; static int opened_port[8], opened_tls[8], opened_relay[8];
static int fail_open, slice = 700, ticks;
static int net_why_asked;

static int conn_open(const char* host, int port, int tls, int rel) {
    if (fail_open) return rel ? -5 : -3;
    int c = nconn < 8 ? nconn : 7;
    snprintf(opened_host[c], 64, "%s", host); opened_port[c] = port; opened_tls[c] = tls; opened_relay[c] = rel;
    sentn[c] = 0; nconn++;
    ans_pos = 0; ans_open = 1;
    return 10 + c;
}
static int conn_read(uint32_t out, int max) {
    const char* r = ans_i < nans ? answers[ans_i] : NULL;
    if (!r) return 0;                                       /* nothing, ever: the server says nothing */
    int left = (int)strlen(r) - ans_pos;
    if (left <= 0) return -1;                               /* closed by the other end */
    if (stall > 0 && ans_pos > 0) { stall--; return 0; }    /* nothing yet */
    int k = left < max ? left : max;
    if (k > slice) k = slice;
    wr(out, r + ans_pos, (size_t)k); ans_pos += k;
    return k;
}

typedef struct { char name[40]; int np, ret; } ext;
static ext exts[64]; static int nexts;

static int host(void* u, int32_t* st, int* sp) {
    ext* e = u;
    *sp -= e->np;
    int32_t* a = st + *sp, v = 0;
    const char* n = e->name;
    char s[256];
    if (!strcmp(n, "host_providers")) {
        rds((uint32_t)a[0], s, sizeof s);
        v = !strcmp(s, "ip_state") ? 1 : !strcmp(s, "https_open") ? relay : 0;
    } else if (!strcmp(n, "host_cas10_get")) v = a[2];
    else if (!strcmp(n, "ip_state")) v = wifi;
    else if (!strcmp(n, "ip_pump")) { ticks++; v = 1; }
    else if (!strcmp(n, "https_open")) { rds((uint32_t)a[0], s, 64); v = conn_open(s, a[1], 0, 1); }
    else if (!strcmp(n, "host_tcp_open") || !strcmp(n, "host_tls_open")) {
        rds((uint32_t)a[0], s, 64); v = conn_open(s, a[1], n[6] == 'l', 0);
    }
    else if (!strcmp(n, "host_tcp_state") || !strcmp(n, "host_tls_state")) v = 3;
    else if (!strcmp(n, "https_write") || !strcmp(n, "host_tcp_write") || !strcmp(n, "host_tls_write")) {
        int c = a[0] - 10;
        v = a[2] > 1000 ? 1000 : a[2];                      /* a socket takes part of it */
        if (n[0] == 'h' && n[1] == 't') v = a[2];          /* the relay keeps it all */
        if (c >= 0 && c < 8 && sentn[c] + v < 16384) { rd((uint32_t)a[1], sent[c] + sentn[c], (size_t)v); sentn[c] += v; sent[c][sentn[c]] = 0; }
    }
    else if (!strcmp(n, "https_read")) { v = conn_read((uint32_t)a[1], a[2]); if (v < 0) v = 0; }
    else if (!strcmp(n, "host_tcp_read") || !strcmp(n, "host_tls_read")) v = conn_read((uint32_t)a[1], a[2]);
    else if (!strcmp(n, "https_close") || !strcmp(n, "host_tcp_close") || !strcmp(n, "host_tls_close")) {
        if (ans_open) { ans_i++; ans_open = 0; }
    }
    else if (!strcmp(n, "host_net_why")) {
        net_why_asked++;
        const char* w = "name not found (asked the DNS server 10.0.0.1)";
        v = fail_open ? (int)strlen(w) : 0;
        if (v) wr((uint32_t)a[0], w, (size_t)v);
    }
    if (e->ret) st[(*sp)++] = v;
    return 0;
}

static int32_t call(const char* fn, int32_t* a, int n) {
    nb_interp_opts o = { 0 }; o.instructions_max = 2000000000;
    nb_interp_result r = nb_interp_call(P, fn, a, n, &o);
    if (r.trapped) { printf("  trap in %s: %s\n", fn, o.trap_msg); fails++; }
    return r.value;
}

/* strings and room in the module's top 16 KB, as the kernel's bridge */
static uint32_t top;
static uint32_t S(int slot, const char* s) { uint32_t at = top + (uint32_t)slot * 4096; wr(at, s, strlen(s) + 1); return at; }
#define OUTB (top + 3 * 4096)

static int begin(const char* m, const char* url, int blen) {
    int32_t a[3] = { (int32_t)S(0, m), (int32_t)S(1, url), blen };
    return call("http_begin", a, 3);
}
static int header(int h, const char* line) { int32_t a[2] = { h, (int32_t)S(0, line) }; return call("http_header", a, 2); }
static int status(int h) { int32_t a[1] = { h }; return call("http_status", a, 1); }
static void hclose(int h) { int32_t a[1] = { h }; call("http_close", a, 1); }
static int readall(int h, char* out, int max, int piece) {
    int t = 0;
    for (;;) {
        int32_t a[3] = { h, (int32_t)OUTB, piece };
        int k = call("http_read", a, 3);
        if (k <= 0) { out[t] = 0; return k < 0 ? k : t; }
        if (t + k < max) { rd(OUTB, out + t, (size_t)k); t += k; }
    }
}
static const char* why(void) {
    static char w[600];
    int32_t a[2] = { (int32_t)OUTB, 600 };
    int n = call("http_why", a, 2);
    rd(OUTB, w, (size_t)(n > 0 ? n : 0)); w[n > 0 ? n : 0] = 0;
    return w;
}
static void serve(const char* a, const char* b, const char* c) {
    nans = ans_i = 0; nconn = 0;
    answers[nans++] = a; if (b) answers[nans++] = b; if (c) answers[nans++] = c;
}

int main(int argc, char** argv) {
    if (argc < 2) { printf("usage: httptest http.nb\n"); return 2; }
    FILE* f = fopen(argv[1], "rb"); if (!f) return 2;
    static char src[1 << 20]; size_t n = fread(src, 1, sizeof src - 1, f); src[n] = 0; fclose(f);
    static nb_host_binding hb[64];
    for (const char* l = src; (l = strstr(l, "\n// extern ")); l++) {
        const char* q = l + 11; ext* e = &exts[nexts];
        e->ret = strncmp(q, "void", 4) != 0;
        q = strchr(q, ' ') + 1;
        int k = 0; while (q[k] != '(') { e->name[k] = q[k]; k++; }
        const char* r = q + k + 1; if (*r != ')') { e->np = 1; for (; *r != ')'; r++) if (*r == ',') e->np++; }
        hb[nexts] = (nb_host_binding){ e->name, e->np, e->ret, host, e }; nexts++;
    }
    nb_module* m = nb_parse(src, argv[1]);
    nb_bytecode* bc = nb_emit_bytecode(m, 1);
    P = nb_program_link(bc, hb, nexts);
    if (!P) { puts("link failed"); return 1; }
    nb_program_set_initial_pages(P, nb_module_meta(m)->memory);
    call("http_ready", 0, 0);                               /* memory comes with the first call */
    top = (uint32_t)nb_program_mem_size(P) - 16384;
    static char body[20000];

    puts("http: a GET over the relay, a chunked answer");
    wifi = 0;
    CHECK(call("http_ready", 0, 0) == 2, "http_ready: 2, the relay");
    serve("HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nSet-Cookie: a=1; Path=/\r\nset-cookie: b=2\r\nTransfer-Encoding: chunked\r\n\r\n"
          "5\r\nHello\r\n19;ext=1\r\n, chunked world, in two p\r\nA\r\nieces. End\r\n0\r\nX-Trailer: 1\r\n\r\n", 0, 0);
    slice = 7;
    int h = begin("GET", "http://example.com/a/b?c=1#frag", -1);
    CHECK(h > 0, "http_begin gives a handle");
    header(h, "accept: text/html");
    header(h, "x-evil: a\r\nhost: b");
    CHECK(status(h) == 200, "status 200");
    CHECK(opened_relay[0] && !strcmp(opened_host[0], "example.com") && opened_port[0] == 80, "through the relay to example.com:80");
    CHECK(!strncmp(sent[0], "GET /a/b?c=1 HTTP/1.1\r\nhost: example.com\r\naccept: text/html\r\n", 61),
          "GET /a/b?c=1 (no #fragment), host without :80, the caller's line");
    CHECK(strstr(sent[0], "\r\nx-evil: a\r\nconnection: close\r\n\r\n") && !strstr(sent[0], "host: b"),
          "a header line stops at its CR LF; connection: close, the blank line");
    {
        int32_t a[4] = { h, (int32_t)S(0, "Content-TYPE"), (int32_t)OUTB, 100 };
        char t[100] = { 0 }; int k = call("http_get_header", a, 4); rd(OUTB, t, 99);
        CHECK(k == 9 && !strcmp(t, "text/html"), "http_get_header, any letter case");
        a[1] = (int32_t)S(0, "location");
        CHECK(call("http_get_header", a, 4) == -1, "a header that is not there: -1");
        int32_t b[5] = { h, (int32_t)S(0, "set-cookie"), 1, (int32_t)OUTB, 100 };
        k = call("http_header_at", b, 5); rd(OUTB, t, 99);
        CHECK(k == 3 && !strcmp(t, "b=2"), "http_header_at: the second set-cookie");
        b[2] = 0; k = call("http_header_at", b, 5); rd(OUTB, t, 99);
        CHECK(k == 11 && !strcmp(t, "a=1; Path=/"), "http_header_at 0: the first");
        b[2] = 2;
        CHECK(call("http_header_at", b, 5) == -1, "http_header_at past the last: -1");
    }
    int got = readall(h, body, sizeof body, 3);
    CHECK(got == 40 && !strcmp(body, "Hello, chunked world, in two pieces. End"), "the chunked body exactly, 3 bytes a read");
    if (got != 40) printf("    got %d: '%s'\n", got, body);
    hclose(h);
    slice = 700;

    puts("http: https over wifi, a redirect, Content-Length");
    wifi = 1;
    CHECK(call("http_ready", 0, 0) == 1, "http_ready: 1, wifi");
    serve("HTTP/1.1 302 Found\r\nLocation: ../y/z.html?q=2\r\nContent-Length: 5\r\n\r\nmoved",
          "HTTP/1.1 200 OK\r\nContent-Length: 12\r\n\r\nthe new pageEXTRA BYTES", 0);
    h = begin("GET", "https://example.com:8443/x/w.html", -1);
    CHECK(status(h) == 200, "302 followed: 200");
    CHECK(opened_tls[0] && opened_tls[1] && opened_port[0] == 8443 && !opened_relay[0], "TLS over wifi, port 8443, both times");
    if (!opened_tls[1]) printf("    %d %d %d %d %d\n", nconn, opened_tls[0], opened_tls[1], opened_port[1], opened_relay[1]);
    CHECK(!strncmp(sent[0], "GET /x/w.html HTTP/1.1\r\nhost: example.com:8443\r\n", 48), "the host line with its port");
    CHECK(!strncmp(sent[1], "GET /x/../y/z.html?q=2 HTTP/1.1\r\n", 33), "the relative Location against the page's folder");
    {
        int32_t a[3] = { h, (int32_t)OUTB, 200 }; char u[200] = { 0 };
        call("http_url", a, 3); rd(OUTB, u, 199);
        CHECK(!strcmp(u, "https://example.com:8443/x/../y/z.html?q=2"), "http_url: the address answered");
    }
    got = readall(h, body, sizeof body, 4000);
    CHECK(got == 12 && !strcmp(body, "the new page"), "the body stops at its Content-Length");
    hclose(h);

    puts("http: redirects: at most the footer's 5, never for POST");
    {
        const char* loop = "HTTP/1.1 301 Moved\r\nLocation: http://example.com/again\r\nContent-Length: 0\r\n\r\n";
        nans = ans_i = nconn = 0;
        for (int i = 0; i < 8; i++) answers[nans++] = loop;
        h = begin("GET", "http://example.com/", -1);
        CHECK(status(h) == 301 && nconn == 6, "301 after 5 hops (6 connections)");
        hclose(h);
        nans = ans_i = nconn = 0; answers[nans++] = loop;
        h = begin("POST", "http://example.com/form", 11);
        int32_t a[3] = { h, (int32_t)S(0, "hello world"), 11 };
        CHECK(call("http_write", a, 3) == 11, "http_write: the body");
        CHECK(status(h) == 301 && nconn == 1, "POST: the 301 is the answer");
        CHECK(strstr(sent[0], "\r\ncontent-length: 11\r\nconnection: close\r\n\r\nhello world") != NULL,
              "content-length, then the body after the head");
        hclose(h);
    }

    puts("http: a POST in pieces over TCP, read as it comes");
    {
        static char big[9001]; for (int i = 0; i < 9000; i++) big[i] = (char)('a' + i % 26); big[9000] = 0;
        serve("HTTP/1.1 200 OK\r\nContent-Length: 29\r\n\r\nfirst piece|second piece|end.", 0, 0);
        h = begin("POST", "http://192.168.1.50:9931/v1/chat/completions", 9000);
        header(h, "content-type: application/json");
        for (int i = 0; i < 9000; i += 4000) {
            int k = 9000 - i < 4000 ? 9000 - i : 4000;
            uint32_t at = S(1, ""); wr(at, big + i, (size_t)k);
            int32_t a[3] = { h, (int32_t)at, k }; call("http_write", a, 3);
        }
        const char* b = strstr(sent[0], "\r\n\r\n");
        CHECK(!opened_tls[0] && !opened_relay[0] && !strcmp(opened_host[0], "192.168.1.50") && opened_port[0] == 9931,
              "plain TCP over wifi to 192.168.1.50:9931");
        CHECK(strstr(sent[0], "\r\nhost: 192.168.1.50:9931\r\n") && b && !strcmp(b + 4, big), "all 9000 bytes after the head");
        slice = 6;
        CHECK(status(h) == 200, "200");
        stall = 3;
        int32_t a[3] = { h, (int32_t)OUTB, 4000 };
        int k = call("http_read", a, 3);
        char first[64] = { 0 }; if (k > 0 && k < 64) rd(OUTB, first, (size_t)k);
        CHECK(k > 0 && k <= 6, "the first read gives what has come, no waiting for the rest");
        got = readall(h, body, sizeof body, 4000);
        strcat(first, body); if (strcmp(first, "first piece|second piece|end.")) printf("    k %d got %d: %s\n", k, got, first);
        CHECK(got == 29 - k && !strcmp(first, "first piece|second piece|end."), "then the rest");
        hclose(h);
        slice = 700; stall = 0;
    }

    puts("http: failures, in words");
    wifi = 0; relay = 0;
    CHECK(call("http_ready", 0, 0) == 0, "http_ready: 0, no way out");
    h = begin("GET", "http://example.com/", -1);
    CHECK(status(h) == -1 && strstr(why(), "no network"), "no network: -1, said so");
    hclose(h);
    CHECK(begin("GET", "ftp://example.com/", -1) == -2 && strstr(why(), "not an address"), "not an address: -2");
    CHECK(begin("GET", "http:///x", -1) == -2, "no host: -2");
    wifi = 1; relay = 1; fail_open = 1;
    h = begin("GET", "https://nowhere.example/", -1);
    CHECK(status(h) == -3 && strstr(why(), "name not found (asked the DNS server"), "could not connect: -3, the network's own words");
    hclose(h);
    fail_open = 0; wifi = 0;
    h = begin("GET", "http://example.com/", -1);
    serve("", 0, 0); answers[0] = "HTTP/1.1 200";     /* the relay: a head that never ends */
    CHECK(status(h) == -5 && strstr(why(), "could not be read"), "an answer without its head's end: -5");
    hclose(h);
    wifi = 1; nans = ans_i = 0; answers[nans++] = NULL;
    h = begin("GET", "http://example.com/", -1);
    int t0 = ticks;
    CHECK(status(h) == -6 && strstr(why(), "no answer in time"), "no answer: -6 after the footer's read_wait");
    CHECK(ticks - t0 >= 9000, "read_wait 180 s: 9000 waits of 20 ms");
    hclose(h);
    {
        int32_t a[1] = { 7 };
        CHECK(call("http_status", a, 1) == -9, "not a handle: -9");
    }

    puts("http: links made absolute (http_resolve)");
    {
        const char* base = "http://example.org/docs/index.html?x=1#top";
        const char* cases[][2] = {
            { "/about", "http://example.org/about" },
            { "page2.html", "http://example.org/docs/page2.html" },
            { "https://other.net/x?y=1#frag", "https://other.net/x?y=1#frag" },
            { "//cdn.example/x.js", "http://cdn.example/x.js" },
            { "?p=2", "http://example.org/docs/index.html?p=2" },
            { "#top", "" }, { "mailto:a@b.c", "" }, { "javascript:void(0)", "" },
        };
        int ok = 1;
        for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            int32_t a[4] = { (int32_t)S(0, base), (int32_t)S(1, cases[i][0]), (int32_t)OUTB, 300 };
            char o[300] = { 0 }; int k = call("http_resolve", a, 4); if (k > 0) rd(OUTB, o, (size_t)k);
            if (strcmp(o, cases[i][1]) || k != (int)strlen(cases[i][1])) { printf("    %s -> '%s'\n", cases[i][0], o); ok = 0; }
        }
        CHECK(ok, "/path, relative, whole, //host, ?query; #, mailto:, javascript: not");
        int32_t a[4] = { (int32_t)S(0, "http://example.org"), (int32_t)S(1, "a.html"), (int32_t)OUTB, 300 };
        char o[300] = { 0 }; call("http_resolve", a, 4); rd(OUTB, o, 299);
        CHECK(!strcmp(o, "http://example.org/a.html"), "a base without a path");
    }

    puts("http: a server's side");
    {
        const char* req = "POST /K7M2QX?x HTTP/1.1\r\nHost: 10.0.0.5\r\nContent-length:  42\r\n\r\nt=body";
        uint32_t at = S(0, req); int rn = (int)strlen(req);
        int32_t a[2] = { (int32_t)at, rn - 7 };
        CHECK(call("http_head_end", a, 2) == 0, "http_head_end: 0 until the blank line has come");
        a[1] = rn;
        int he = call("http_head_end", a, 2);
        CHECK(he == rn - 6, "then the head's length");
        int32_t b[3] = { (int32_t)at, he, (int32_t)S(1, "Content-Length") };
        CHECK(call("http_head_num", b, 3) == 42, "http_head_num: Content-Length 42");
        b[2] = (int32_t)S(1, "x-none");
        CHECK(call("http_head_num", b, 3) == -1, "none: -1");
        int32_t c[4] = { (int32_t)at, he, (int32_t)OUTB, 64 }; char w[64] = { 0 };
        CHECK(call("http_method", c, 4) == 4 && (rd(OUTB, w, 63), !strcmp(w, "POST")), "http_method: POST");
        CHECK(call("http_target", c, 4) == 9 && (rd(OUTB, w, 63), !strcmp(w, "/K7M2QX?x")), "http_target: /K7M2QX?x");
        int32_t d[5] = { 200, (int32_t)S(1, "text/html; charset=utf-8"), 120, (int32_t)OUTB, 400 };
        char r[400] = { 0 }; int k = call("http_reply", d, 5); rd(OUTB, r, 399);
        CHECK(k == (int)strlen(r) && !strcmp(r, "HTTP/1.0 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
              "Content-Length: 120\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n"), "http_reply: 200, its head");
        int32_t e[5] = { 404, (int32_t)S(1, "text/plain"), -1, (int32_t)OUTB, 400 };
        memset(r, 0, sizeof r); call("http_reply", e, 5); rd(OUTB, r, 399);
        CHECK(!strncmp(r, "HTTP/1.0 404 Not Found\r\n", 24) && !strstr(r, "Length"), "404, no length given");
    }

    puts("http: close wipes the slot");
    {
        serve("HTTP/1.1 204 No Content\r\n\r\n", 0, 0);
        wifi = 1;
        h = begin("POST", "https://api.example/v1", 0);
        header(h, "x-api-key: sk-ant-secret-123");
        status(h);
        hclose(h);
        size_t sz = nb_program_mem_size(P) - 16384; uint8_t* mem = malloc(sz); rd(0, mem, sz);
        int found = 0; for (size_t i = 0; i + 10 < sz; i++) if (!memcmp(mem + i, "sk-ant-sec", 10)) found = 1;
        CHECK(!found, "the key is nowhere in its memory (but the bridge's)");
        free(mem);
    }

    printf("http: %s\n", fails ? "FAILED" : "all checks pass");
    return fails != 0;
}
