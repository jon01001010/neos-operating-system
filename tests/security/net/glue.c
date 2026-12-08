/* glue.c: see glue.h. The real net/neos_net.c is included below. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "../../../net/neos_net.c"
#include "nb_parse.h"
#include "nb_emit_bytecode.h"
#include "nb_interp.h"
#include "glue.h"

const uint8_t MY_MAC[6]   = { 2, 0, 0, 0, 0, 1 };
const uint8_t PEER_MAC[6] = { 2, 0, 0, 0, 0, 0x99 };

/* ── the kernel stand-in ── */
static void* g_slot;
void** kernel_ctx_slot(void) { return &g_slot; }
static struct { char name[40]; native_fn fn; } g_fns[64];
static int g_nfns;
int kernel_register_function(kernel_t* k, const char* module, const char* fn,
                             const wasm_type* params, int n_params, wasm_type ret,
                             native_fn fn_ptr, uint32_t wasm_index, void* user) {
    (void)k; (void)module; (void)params; (void)n_params; (void)ret; (void)wasm_index; (void)user;
    snprintf(g_fns[g_nfns].name, sizeof g_fns[0].name, "%s", fn);
    g_fns[g_nfns++].fn = fn_ptr;
    return K_OK;
}

/* ── the module's memory: a real NB program; nb_runtime_mem_* forward to
 * nb_program_mem_* exactly as nb/nb_runtime.c does ── */
static nb_program* g_prog;
struct nb_runtime { nb_program* prog; };
static struct nb_runtime g_rt;
int nb_runtime_mem_read(nb_runtime* rt, uint32_t addr, uint8_t* buf, size_t max_len, size_t* out_len) {
    if (!rt || !rt->prog) return -1;
    return nb_program_mem_read(rt->prog, addr, buf, max_len, out_len);
}
int nb_runtime_mem_write(nb_runtime* rt, uint32_t addr, const uint8_t* buf, size_t len) {
    if (!rt || !rt->prog) return -1;
    return nb_program_mem_write(rt->prog, addr, buf, len);
}
static const char* TINY =
    "// cas9: 1\n// name: secnet\n// version: 1\n// category: app\n"
    "// description: memory for the net tests\n// format: nb\n// decoder: kernel\n"
    "// memory: 4\n// init:\n// public:\n// host:\n//\n";
void g_init(int pages) {
    nb_module* pm = nb_parse(TINY, "secnet.nb");
    nb_bytecode* bc = pm ? nb_emit_bytecode(pm, 1) : NULL;
    g_prog = bc ? nb_program_link(bc, NULL, 0) : NULL;
    if (!g_prog) { printf("secnet: could not make the module\n"); exit(2); }
    nb_program_set_initial_pages(g_prog, pages);
    g_rt.prog = g_prog;
    g_slot = &g_rt;
    if (neos_net_register(NULL, NULL)) { printf("secnet: register failed\n"); exit(2); }
}
size_t g_mem_size(void) { return nb_program_mem_size(g_prog); }
void g_mem_put(uint32_t a, const void* s, size_t n) { if (nb_program_mem_write(g_prog, a, s, n)) { printf("mem_put %u failed\n", a); exit(2); } }
void g_mem_get(uint32_t a, void* o, size_t n) { size_t g; nb_program_mem_read(g_prog, a, o, n, &g); }
void g_str(uint32_t a, const char* s) { g_mem_put(a, s, strlen(s) + 1); }
int32_t g_call(const char* fn, int n, ...) {
    wasm_val a[8] = { 0 }, r = { 0 };
    va_list ap; va_start(ap, n);
    for (int i = 0; i < n; i++) { a[i].t = WT_I32; a[i].v.i32 = va_arg(ap, int32_t); }
    va_end(ap);
    for (int i = 0; i < g_nfns; i++)
        if (!strcmp(g_fns[i].name, fn)) { g_fns[i].fn(NULL, a, n, &r); return r.v.i32; }
    printf("no function %s\n", fn); exit(2);
}

/* ── clock, randomness ── */
extern uint64_t g_us;   /* glue_clock.c: overrides the weak pi_timer_us */
static uint32_t g_rs = 0x12345678;
void g_seed(uint32_t s) { g_rs = s ? s : 1; }
uint32_t arch_random32(void) { g_rs ^= g_rs << 13; g_rs ^= g_rs >> 17; g_rs ^= g_rs << 5; return g_rs; }
void g_tick(uint32_t ms) { g_us += (uint64_t)ms * 1000; g_call("host_net_poll", 0); }

void g_ifup(int static_ip) {
    g_mem_put(MEM_BUF, MY_MAC, 6);
    g_call("host_net_up", 1, MEM_BUF);
    if (static_ip) {
        dhcp_release_and_stop(&g_netif);
        ip4_addr_t a, m, gw;
        a.addr = MY_IP; gw.addr = GW_IP; m.addr = 0x00ffffffU;
        netif_set_addr(&g_netif, &a, &m, &gw);
        ip_addr_t d; ip_addr_set_ip4_u32(&d, GW_IP);
        dns_setserver(0, &d);
        uint8_t f[1600]; while (g_take(f, sizeof f) > 0) {}   /* drop the DHCP discover */
    }
}

/* ── the wire ── */
int g_take(uint8_t* f, int max) {
    int n = g_call("host_net_output", 2, MEM_BUF + 0x8000, max);
    if (n > 0) g_mem_get(MEM_BUF + 0x8000, f, (size_t)n);
    return n;
}
void g_give(const uint8_t* f, int n) {
    if (n > 1600) n = 1600;
    g_mem_put(MEM_BUF + 0x9000, f, (size_t)n);
    g_call("host_net_input", 2, MEM_BUF + 0x9000, n);
}
static uint8_t g_side[64][1600]; static int g_siden[64], g_sideh, g_sidec;
int g_answer_arp(void) {
    uint8_t f[1600]; int n, k = 0;
    while ((n = g_take(f, sizeof f)) > 0) {
        if (n >= 42 && f[12] == 8 && f[13] == 6 && f[21] == 1) {   /* ARP request */
            uint32_t tpa; memcpy(&tpa, f + 38, 4);
            uint8_t r[64]; int m = mk_arp(r, 2, PEER_MAC, tpa, MY_MAC, MY_IP);
            g_give(r, m); k++;
        } else if (g_sidec < 64) {
            int i = (g_sideh + g_sidec++) % 64;
            memcpy(g_side[i], f, (size_t)n); g_siden[i] = n;
        }
    }
    return k;
}
void g_flush(void) { uint8_t f[1600]; for (int i = 0; i < 20; i++) { g_tick(50); while (g_pending(f, sizeof f) > 0) {} } }
int g_pending(uint8_t* f, int max) {
    g_answer_arp();
    if (!g_sidec) return 0;
    int n = g_siden[g_sideh] < max ? g_siden[g_sideh] : max;
    memcpy(f, g_side[g_sideh], (size_t)n);
    g_sideh = (g_sideh + 1) % 64; g_sidec--;
    return n;
}

/* ── frames ── */
uint16_t csum(const void* d, int n, uint32_t s) {
    const uint8_t* p = d;
    for (int i = 0; i + 1 < n; i += 2) s += (uint32_t)(p[i] << 8 | p[i + 1]);
    if (n & 1) s += (uint32_t)p[n - 1] << 8;
    while (s >> 16) s = (s & 0xffff) + (s >> 16);
    return (uint16_t)~s;
}
static void be16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void be32(uint8_t* p, uint32_t v) { be16(p, (uint16_t)(v >> 16)); be16(p + 2, (uint16_t)v); }
int mk_eth(uint8_t* f, const uint8_t* dst, const uint8_t* src, uint16_t type) {
    memcpy(f, dst, 6); memcpy(f + 6, src, 6); be16(f + 12, type); return 14;
}
int mk_ip(uint8_t* f, uint32_t src, uint32_t dst, uint8_t proto, const uint8_t* pl, int pln) {
    int o = mk_eth(f, MY_MAC, PEER_MAC, 0x0800);
    uint8_t* h = f + o;
    memset(h, 0, 20);
    h[0] = 0x45; be16(h + 2, (uint16_t)(20 + pln)); be16(h + 4, 1); h[8] = 64; h[9] = proto;
    memcpy(h + 12, &src, 4); memcpy(h + 16, &dst, 4);
    be16(h + 10, csum(h, 20, 0));
    memcpy(h + 20, pl, (size_t)pln);
    return o + 20 + pln;
}
static uint32_t pseudo(uint32_t src, uint32_t dst, uint8_t proto, int len) {
    uint8_t ph[12]; memcpy(ph, &src, 4); memcpy(ph + 4, &dst, 4); ph[8] = 0; ph[9] = proto; be16(ph + 10, (uint16_t)len);
    uint32_t s = 0; for (int i = 0; i < 12; i += 2) s += (uint32_t)(ph[i] << 8 | ph[i + 1]);
    return s;
}
int mk_udp(uint8_t* f, uint32_t src, uint32_t dst, uint16_t sp, uint16_t dp, const uint8_t* pl, int pln) {
    uint8_t u[1600]; be16(u, sp); be16(u + 2, dp); be16(u + 4, (uint16_t)(8 + pln)); be16(u + 6, 0);
    if (pln) memcpy(u + 8, pl, (size_t)pln);
    uint16_t c = csum(u, 8 + pln, pseudo(src, dst, 17, 8 + pln)); be16(u + 6, c ? c : 0xffff);
    return mk_ip(f, src, dst, 17, u, 8 + pln);
}
int mk_tcp(uint8_t* f, uint32_t src, uint32_t dst, uint16_t sp, uint16_t dp,
           uint32_t seq, uint32_t ack, uint8_t flags, uint16_t win,
           const uint8_t* opt, int optn, const uint8_t* pl, int pln) {
    uint8_t t[1600]; int hl = 20 + ((optn + 3) & ~3);
    memset(t, 0, (size_t)hl);
    be16(t, sp); be16(t + 2, dp); be32(t + 4, seq); be32(t + 8, ack);
    t[12] = (uint8_t)((hl / 4) << 4); t[13] = flags; be16(t + 14, win);
    if (optn) memcpy(t + 20, opt, (size_t)optn);
    if (pln) memcpy(t + hl, pl, (size_t)pln);
    be16(t + 16, csum(t, hl + pln, pseudo(src, dst, 6, hl + pln)));
    return mk_ip(f, src, dst, 6, t, hl + pln);
}
int mk_arp(uint8_t* f, int op, const uint8_t* sha, uint32_t spa, const uint8_t* tha, uint32_t tpa) {
    int o = mk_eth(f, op == 1 ? (const uint8_t*)"\xff\xff\xff\xff\xff\xff" : MY_MAC, sha, 0x0806);
    uint8_t* a = f + o;
    be16(a, 1); be16(a + 2, 0x0800); a[4] = 6; a[5] = 4; be16(a + 6, (uint16_t)op);
    memcpy(a + 8, sha, 6); memcpy(a + 14, &spa, 4); memcpy(a + 18, tha, 6); memcpy(a + 24, &tpa, 4);
    return o + 28;
}

/* ── a TCP peer ── */
static uint32_t rd32be(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
int peer_accept(peer* p) {
    uint8_t f[1600]; int n;
    for (int tries = 0; tries < 50; tries++) {
        while ((n = g_pending(f, sizeof f)) > 0) {
            if (n < 54 || f[23] != 6) continue;
            const uint8_t* t = f + 14 + (f[14] & 15) * 4;
            if (!(t[13] & 0x02)) continue;   /* SYN */
            memcpy(&p->ip, f + 30, 4);
            p->lport = (uint16_t)(t[0] << 8 | t[1]);
            p->port = (uint16_t)(t[2] << 8 | t[3]);
            p->rcv = rd32be(t + 4) + 1;
            p->snd = 0x10000000;
            uint16_t ms = p->mss ? p->mss : 1460;
            uint8_t mss[4] = { 2, 4, (uint8_t)(ms >> 8), (uint8_t)ms };
            n = mk_tcp(f, p->ip, MY_IP, p->port, p->lport, p->snd, p->rcv, 0x12, p->win ? p->win : 65535, mss, 4, NULL, 0);
            g_give(f, n);
            p->snd++;
            return 0;
        }
        g_tick(100);
    }
    return -1;
}
void peer_send(peer* p, const void* d, int n, uint8_t flags) {
    uint8_t f[1600];
    while (n >= 0) {
        int k = n > 1400 ? 1400 : n;
        int m = mk_tcp(f, p->ip, MY_IP, p->port, p->lport, p->snd, p->rcv, (uint8_t)(flags | 0x10), p->win ? p->win : 65535, NULL, 0, d, k);
        g_give(f, m);
        p->snd += (uint32_t)k + ((flags & 1) && k == n ? 1 : 0);
        d = (const uint8_t*)d + k; n -= k;
        if (n == 0) break;
    }
}
int peer_recv(peer* p, uint8_t* out, int max) {
    uint8_t f[1600]; int n, got = 0;
    g_answer_arp();
    while ((n = g_pending(f, sizeof f)) > 0) {
        if (n < 54 || f[23] != 6) continue;
        uint32_t dst; memcpy(&dst, f + 30, 4);
        const uint8_t* t = f + 14 + (f[14] & 15) * 4;
        uint16_t sp = (uint16_t)(t[0] << 8 | t[1]), dp = (uint16_t)(t[2] << 8 | t[3]);
        if (dst != p->ip || sp != p->lport || dp != p->port) continue;
        int iplen = f[16] << 8 | f[17], hl = (f[14] & 15) * 4, thl = (t[12] >> 4) * 4;
        int dl = iplen - hl - thl;
        if (dl > 0 && got + dl <= max) { memcpy(out + got, t + thl, (size_t)dl); got += dl; }
        if (dl > 0) {
            p->rcv = rd32be(t + 4) + (uint32_t)dl;
            uint8_t a[1600]; int m = mk_tcp(a, p->ip, MY_IP, p->port, p->lport, p->snd, p->rcv, 0x10, p->win ? p->win : 65535, NULL, 0, NULL, 0);
            g_give(a, m);
        }
    }
    return got;
}

/* ── a TLS test pipe (tlsread.c): handle h's Mbed TLS context reads and
 * writes a local socket instead of lwIP, its TCP slot is marked open, and
 * the test CA is added to the roots. Only the transport under Mbed TLS is
 * changed; host_tls_state/read/write run unchanged. ── */
#include <errno.h>
#include <sys/socket.h>
static int fd_send(void* ctx, const unsigned char* b, size_t len) {
    ssize_t k = send(*(int*)ctx, b, len, MSG_DONTWAIT);
    if (k < 0) return errno == EAGAIN ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_NET_SEND_FAILED;
    return (int)k;
}
static int fd_recv(void* ctx, unsigned char* b, size_t len) {
    ssize_t k = recv(*(int*)ctx, b, len, MSG_DONTWAIT);
    if (k < 0) return errno == EAGAIN ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_NET_RECV_FAILED;
    return (int)k;
}
static int g_pipefd;
int g_tls_testpipe(int h, int fd, const char* ca_pem) {
    if (h < 1 || h > NCONN || !g_tls[h - 1].used) return -1;
    if (mbedtls_x509_crt_parse(&g_roots, (const unsigned char*)ca_pem, strlen(ca_pem) + 1)) return -2;
    g_pipefd = fd;
    g_conn[h - 1].state = 3;
    mbedtls_ssl_set_bio(&g_tls[h - 1].ssl, &g_pipefd, fd_send, fd_recv, NULL);
    return 0;
}
