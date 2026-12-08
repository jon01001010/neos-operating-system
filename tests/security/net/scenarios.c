/* scenarios.c: handle misuse and lifecycle tests for net/neos_net.c.
 *
 * Every module that may call host_tcp_* / host_tls_* is in the system
 * domain, so "module A" and "module B" below are two such modules (say
 * the browser and the agent): the kernel passes their calls straight to
 * these functions, with no owner check. Each scenario prints PASS (held)
 * or FINDING (the misuse worked) with what was seen.
 *
 * usage: scenarios            all the safe scenarios
 *        scenarios outneg     host_net_output(buf, -1): memory overwrite (ASan stops it)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include "glue.h"

static int findings, passes;
#define FINDING(...) do { printf("FINDING "); printf(__VA_ARGS__); printf("\n"); findings++; } while (0)
#define PASS(...)    do { printf("PASS    "); printf(__VA_ARGS__); printf("\n"); passes++; } while (0)

static int32_t tcp_open(const char* host, int port) { g_str(MEM_HOST, host); return g_call("host_tcp_open", 2, MEM_HOST, port); }
static int32_t tls_open(const char* host, int port) { g_str(MEM_HOST, host); return g_call("host_tls_open", 2, MEM_HOST, port); }
static int32_t tcp_read(int h, char* out, int max) {
    int32_t k = g_call("host_tcp_read", 3, h, MEM_BUF, max);
    if (k > 0 && out) { g_mem_get(MEM_BUF, out, (size_t)k); out[k] = 0; }
    return k;
}
static int32_t tcp_write(int h, const char* s) { g_mem_put(MEM_BUF, s, strlen(s)); return g_call("host_tcp_write", 3, h, MEM_BUF, (int)strlen(s)); }
static void pump(int n) { for (int i = 0; i < n; i++) { g_answer_arp(); g_tick(10); } }

/* an open connection from handle h to its peer */
static int connect_to(peer* p, int h) {
    g_answer_arp();
    if (peer_accept(p)) return -1;
    pump(3);
    return g_call("host_tcp_state", 1, h) == 3 ? 0 : -1;
}

static void s_bad_handles(void) {
    const int32_t bad[] = { 0, -1, 5, 6, 100, INT_MAX, INT_MIN };
    const char* fn1[] = { "host_tcp_state", "host_tcp_close", "host_tls_state", "host_tls_error", "host_tls_close" };
    const char* fn3[] = { "host_tcp_read", "host_tcp_write", "host_tls_read", "host_tls_write" };
    int calls = 0;
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        for (size_t f = 0; f < 5; f++) { g_call(fn1[f], 1, bad[i]); calls++; }
        for (size_t f = 0; f < 4; f++) {
            g_call(fn3[f], 3, bad[i], MEM_BUF, 100); g_call(fn3[f], 3, bad[i], -1, -1);
            g_call(fn3[f], 3, bad[i], (int32_t)g_mem_size() - 2, INT_MAX); calls += 3;
        }
    }
    /* bad addresses and sizes on a real handle that is not open */
    for (int h = 1; h <= 4; h++) {
        g_call("host_tcp_read", 3, h, -1, 4096); g_call("host_tcp_read", 3, h, MEM_BUF, INT_MIN);
        g_call("host_tcp_write", 3, h, -1, 4096); g_call("host_tcp_write", 3, h, MEM_BUF, -5);
        calls += 4;
    }
    g_call("host_tcp_open", 2, -1, 80); g_call("host_tcp_open", 2, (int32_t)g_mem_size() - 1, 80);
    g_call("host_tls_open", 2, -1, 443); calls += 3;
    PASS("bad handles, addresses and sizes: %d calls, no crash, no memory error (UBSan: handle INT_MIN - 1 is a signed overflow, harmless here)", calls);
}

static void s_five(void) {
    int32_t h[5];
    for (int i = 0; i < 5; i++) h[i] = tcp_open("10.0.0.1", 1000 + i);
    printf("        five opens -> %d %d %d %d %d\n", h[0], h[1], h[2], h[3], h[4]);
    if (h[4] == -2 && h[0] == 1 && h[3] == 4) PASS("a fifth connection is refused (-2), the four are 1..4");
    else FINDING("five connections: unexpected handles");
    for (int i = 0; i < 4; i++) g_call("host_tcp_close", 1, h[i]);
    pump(5);
    /* double close and use after close */
    int32_t a = g_call("host_tcp_close", 1, 1), b = g_call("host_tcp_close", 1, 1);
    int32_t st = g_call("host_tcp_state", 1, 1), rd = tcp_read(1, NULL, 100), wr = tcp_write(1, "x");
    if (a == 0 && b == 0 && st == 0 && rd == 0 && wr == -1)
        PASS("double close is harmless; after close: state 0, read 0, write -1");
    else FINDING("after close: close %d %d state %d read %d write %d", a, b, st, rd, wr);
}

/* known issue (conntemp): no owner on a handle */
static void s_cross_read(void) {
    peer p = { 0 };
    int32_t h = tcp_open("10.0.0.1", 80);            /* module A */
    if (h < 0 || connect_to(&p, h)) { printf("        cross-read: no connection\n"); return; }
    peer_send(&p, "SECRET-for-A", 12, 0x08);
    pump(2);
    char buf[64];
    int32_t k = tcp_read(h, buf, 63);                /* module B, A's handle */
    int32_t w = tcp_write(h, "GET /from-B\r\n");     /* module B writes into A's connection */
    pump(2);
    uint8_t got[2000]; int n = peer_recv(&p, got, sizeof got - 1); got[n] = 0;
    if (k == 12 && w > 0 && strstr((char*)got, "from-B"))
        FINDING("[known: conntemp] module B read A's bytes \"%s\" through handle %d and its write reached A's peer (\"%.13s\")", buf, h, got);
    else PASS("cross read refused (k=%d w=%d)", k, w);
    g_call("host_tcp_close", 1, h); pump(3);
}

/* a slot is reused while its owner still holds the handle: after the
 * peer closed (state 4) or the connection failed (state -1) */
static void s_reuse_after_fin(void) {
    peer pa = { 0 }, pb = { 0 };
    int32_t ha = tcp_open("10.0.0.1", 81);                    /* A */
    if (ha < 0 || connect_to(&pa, ha)) { printf("        reuse: no connection\n"); return; }
    peer_send(&pa, "A-unread-reply", 14, 0x08 | 0x01);        /* data + FIN */
    pump(2);
    int32_t sa = g_call("host_tcp_state", 1, ha);
    int32_t hb = tcp_open("10.0.0.1", 82);                    /* B, before A read or closed */
    if (hb < 0 || connect_to(&pb, hb)) { printf("        reuse: no second connection\n"); return; }
    peer_send(&pb, "B-private", 9, 0x08);
    pump(2);
    char buf[64];
    int32_t k = tcp_read(ha, buf, 63);                        /* A reads its handle */
    if (hb == ha && k > 0 && !strncmp(buf, "B-private", 9))
        FINDING("A's handle %d (state %d: peer closed, 14 bytes unread) was given to B's new connection: A's reply lost, A then read B's bytes \"%s\"", ha, sa, buf);
    else PASS("reuse after FIN: A read %d \"%s\" (handles %d %d)", k, k > 0 ? buf : "", ha, hb);
    g_call("host_tcp_close", 1, hb); pump(3);
}

/* a close while the name is resolving leaves the DNS callback pointing
 * at the slot; the next connection in that slot is taken over by the answer */
static uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }
static void s_dns_race(void) {
    int32_t ha = tcp_open("evil.test", 8080);                 /* A */
    g_answer_arp();
    uint8_t q[1600]; int qn = 0;
    for (int i = 0; i < 10 && !qn; i++) {
        int n = g_pending(q, sizeof q);
        if (n > 42 && q[23] == 17 && rd16(q + 36) == 53) qn = n; else if (!n) g_tick(10);
    }
    if (!qn) { printf("        dns race: no query\n"); return; }
    int32_t ca = g_call("host_tcp_close", 1, ha);             /* A gives up while resolving */
    int32_t hb = tcp_open("10.0.0.1", 8080);                  /* B: a local model server, plain HTTP */
    g_answer_arp();
    peer pb = { 0 };
    if (peer_accept(&pb)) { printf("        dns race: B's SYN not seen\n"); return; }
    /* the DNS answer for A's name arrives now: evil.test is 10.6.6.6 */
    int ql = qn - 42;
    uint8_t ans[600]; memcpy(ans, q + 42, (size_t)ql);
    ans[2] = 0x81; ans[3] = 0x80; ans[7] = 1;                 /* response, 1 answer */
    uint8_t rr[16] = { 0xc0, 0x0c, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 10, 6, 6, 6 };
    memcpy(ans + ql, rr, 16);
    uint32_t src; memcpy(&src, q + 30, 4);
    uint8_t f[1600]; int m = mk_udp(f, src, MY_IP, 53, rd16(q + 34), ans, ql + 16);
    g_give(f, m);
    pump(2);
    peer pe = { 0 };
    int got_evil = peer_accept(&pe) == 0;
    uint32_t eip = pe.ip;
    if (got_evil) {
        pump(3);
        peer_send(&pe, "HTTP/1.1 200 OK\r\n\r\n{evil}", 25, 0x08);
        pump(3);
    }
    char buf[128]; int32_t k = tcp_read(hb, buf, 127);
    int32_t w = tcp_write(hb, "POST /v1/chat");
    pump(3);
    uint8_t to_evil[2000]; int ne = got_evil ? peer_recv(&pe, to_evil, sizeof to_evil - 1) : 0; to_evil[ne] = 0;
    if (got_evil && eip == 0x0606060aU)
        FINDING("A closed handle %d (%d) while resolving; B's next connection (handle %d, to 10.0.0.1:8080) was then also connected by the late DNS answer to 10.6.6.6:%u; B read \"%s\" from it, B's write %d -> evil peer got %d bytes \"%s\"",
                ha, ca, hb, pe.port, k > 0 ? buf : "", w, ne, (char*)to_evil);
    else PASS("dns race: no connection to the late answer's address");
    g_call("host_tcp_close", 1, hb); pump(5);
}

/* a TLS context left in a slot (its TCP failed) runs over the next
 * connection in that slot, another module's */
static void s_stale_tls(void) {
    int32_t ha = tls_open("10.0.0.1", 443);                    /* A */
    peer pa = { 0 };
    g_answer_arp();
    if (ha < 0 || peer_accept(&pa)) { printf("        stale tls: no connection (h=%d)\n", ha); return; }
    pump(2);
    g_call("host_tls_state", 1, ha);                           /* A: ClientHello out */
    pump(2);
    uint8_t junk[4000]; peer_recv(&pa, junk, sizeof junk);
    /* the peer resets: the TCP slot fails (-1) */
    peer_send(&pa, NULL, 0, 0x04);
    pump(2);
    int32_t ta = g_call("host_tcp_state", 1, ha);
    int32_t hb = tcp_open("10.0.0.1", 80);                     /* B: plain HTTP */
    peer pb = { 0 };
    if (hb < 0 || connect_to(&pb, hb)) { printf("        stale tls: B no connection\n"); return; }
    peer_send(&pb, "B-reply-bytes", 13, 0x08);
    pump(2);
    int32_t sa = g_call("host_tls_state", 1, ha);              /* A polls its TLS handle */
    pump(2);
    char buf[64]; int32_t k = tcp_read(hb, buf, 63);           /* B reads */
    uint8_t to_b[4000]; int n = peer_recv(&pb, to_b, sizeof to_b);
    int hello = n > 5 && to_b[0] == 0x16 && to_b[1] == 3;
    if (hb == ha && (hello || k != 13))
        FINDING("A's TLS handle %d (TCP state %d after a reset) kept its Mbed TLS context; B got slot %d for plain TCP; A's host_tls_state (-> %d, error %d) %s B's stream: B's peer got %d bytes from A, B read %d of its 13-byte reply: \"%s\" (the first %d eaten by A's TLS)",
                ha, ta, hb, sa, g_call("host_tls_error", 1, ha), hello ? "wrote a TLS record into" : "read from", n, k, k > 0 ? buf : "", 13 - (k > 0 ? k : 0));
    else PASS("stale tls: no effect on B (n=%d k=%d)", n, k);
    g_call("host_tcp_close", 1, hb); g_call("host_tls_close", 1, ha); pump(5);
}

/* more than RXBUF (64 KiB) before the module reads: the rest is ACKed and dropped */
static void s_rx_overflow(void) {
    peer p = { 0 };
    int32_t h = tcp_open("10.0.0.1", 83);
    if (h < 0 || connect_to(&p, h)) { printf("        rx: no connection\n"); return; }
    static uint8_t big[80000];
    for (int i = 0; i < (int)sizeof big; i++) big[i] = (uint8_t)('a' + (i / 1000) % 26);
    uint32_t base = p.snd;
    int sent = 0;
    while (sent < (int)sizeof big) {
        int k = sizeof big - sent > 1400 ? 1400 : (int)sizeof big - sent;
        peer_send(&p, big + sent, k, 0x08);
        sent += k;
        uint8_t t[2000]; peer_recv(&p, t, sizeof t);  /* take lwIP's ACKs */
    }
    pump(3);
    int total = 0; int32_t k;
    while ((k = g_call("host_tcp_read", 3, h, MEM_BUF, 4096)) > 0) total += k;
    /* A real sender resends what was not acknowledged: from where the
     * module's reading stopped. Data that was ACKed and dropped cannot
     * come back this way (lwIP takes it as old); data refused can. */
    for (int round = 0; round < 50 && total < sent; round++) {
        p.snd = base + (uint32_t)total;
        for (int at = total; at < sent && at < total + 8 * 1400; at += 1400) {
            int n = sent - at > 1400 ? 1400 : sent - at;
            peer_send(&p, big + at, n, 0x08);
            uint8_t t[2000]; peer_recv(&p, t, sizeof t);
        }
        pump(3);
        while ((k = g_call("host_tcp_read", 3, h, MEM_BUF, 4096)) > 0) total += k;
    }
    if (total < sent) FINDING("rx: the peer sent %d bytes, all ACKed (lwIP window kept open by tcp_recved); the module can read %d: %d bytes silently lost (net/neos_net.c on_recv)", sent, total, sent - total);
    else PASS("rx: %d of %d", total, sent);
    g_call("host_tcp_close", 1, h); pump(5);
}

/* a peer with a window of 1 byte, then 4: lwIP's tcp_write asserts
 * (mss_local >= last segment) fail; NEos's LWIP_PLATFORM_ASSERT prints
 * and goes on with a wrapped u16 `space` */
static int out_big;
static void s_tiny_window(void) {
    peer p = { 0 }; p.win = 1;
    int32_t h = tcp_open("10.0.0.1", 85);
    if (h < 0 || connect_to(&p, h)) { printf("        tiny window: no connection\n"); return; }
    static char data[3001]; memset(data, 'x', 3000);
    int32_t w1 = tcp_write(h, data);
    pump(2);
    uint8_t t[20000]; peer_recv(&p, t, sizeof t);
    p.win = 4; peer_send(&p, NULL, 0, 0);          /* a window update: 4 bytes */
    pump(2);
    int32_t w2 = tcp_write(h, data);
    p.win = 65535; peer_send(&p, NULL, 0, 0);
    int maxlen = 0;
    for (int i = 0; i < 20; i++) {
        uint8_t f[1600]; int n;
        g_tick(300);
        while ((n = g_pending(f, sizeof f)) > 0) if (n > maxlen) maxlen = n;
    }
    printf("        tiny window: writes %d %d, largest frame out %d bytes\n", w1, w2, maxlen);
    printf("        (see the [lwip] assert lines above)\n");
    g_call("host_tcp_close", 1, h); pump(5);
}

/* host_net_output with a negative max: (size_t)-1 into nb_program_mem_write */
static void s_outneg(void) {
    tcp_open("10.0.0.1", 84);                   /* something queued: an ARP request */
    printf("        calling host_net_output(buf, -1) with a frame queued\n"); fflush(stdout);
    int32_t r = g_call("host_net_output", 2, MEM_BUF, -1);
    printf("        returned %d (no overwrite)\n", r);
}

int main(int argc, char** argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    g_init(4);
    g_ifup(1);
    if (argc > 1 && !strcmp(argv[1], "outneg")) { s_outneg(); return 0; }
    s_bad_handles();
    s_five();
    g_flush(); s_cross_read();
    g_flush(); s_reuse_after_fin();
    g_flush(); s_dns_race();
    g_flush(); s_stale_tls();
    g_flush(); s_rx_overflow();
    g_flush(); s_tiny_window();
    printf("scenarios: %d held, %d findings\n", passes, findings);
    return 0;
}
