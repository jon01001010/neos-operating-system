/* neos_net.c: lwIP in the kernel, for modules.
 *
 * lwIP never calls the wifi module: the net module (modules/shell/net.nb)
 * carries frames both ways, wl_recv -> host_net_input and
 * host_net_output -> wl_send, and calls host_net_poll for the timers.
 * Modules use TCP through host_tcp_open(host, port) -> handle,
 * host_tcp_write, host_tcp_read, host_tcp_state, host_tcp_close.
 * Everything is polled: no threads, no interrupts (lwIP NO_SYS).
 */
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "lwip/init.h"
#include "lwip/netif.h"
#include "lwip/etharp.h"
#include "lwip/dhcp.h"
#include "lwip/dns.h"
#include "mbedtls/error.h"
#include <stdarg.h>
#include "lwip/tcp.h"
#include "lwip/timeouts.h"
#include "netif/ethernet.h"
#include "mbedtls/ssl.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/x509_crt.h"
#include "mbedtls/net_sockets.h"
#include "kernel.h"
#include "nb_runtime.h"

#define g_primary_rt (*(nb_runtime**)kernel_ctx_slot())
uint32_t arch_random32(void);
uint64_t pi_timer_us(void);
__attribute__((weak)) uint64_t pi_timer_us(void) { return 0; }

unsigned int neos_net_rand(void) { return arch_random32(); }
uint32_t sys_now(void) { return (uint32_t)(pi_timer_us() / 1000); }

static struct netif g_netif;
static int g_up;

/* frames lwIP wants sent, waiting for the net module */
#define OUTQ 16
static uint8_t g_outq[OUTQ][1600];
static uint16_t g_outn[OUTQ];
static int g_outh, g_outc;

static err_t link_output(struct netif* n, struct pbuf* p) {
    (void)n;
    if (g_outc == OUTQ || p->tot_len > 1600) return ERR_MEM;
    int i = (g_outh + g_outc) % OUTQ;
    g_outn[i] = (uint16_t)pbuf_copy_partial(p, g_outq[i], p->tot_len, 0);
    g_outc++;
    return ERR_OK;
}

static err_t netif_setup(struct netif* n) {
    n->name[0] = 'w'; n->name[1] = 'l';
    n->output = etharp_output;
    n->linkoutput = link_output;
    n->mtu = 1500;
    n->hwaddr_len = 6;
    n->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET;
    return ERR_OK;
}

static void put(wasm_val* r, int32_t v) { if (r) { r->t = WT_I32; r->v.i32 = v; } }
static int rd(uint32_t a, void* o, size_t n) { size_t g = 0; return g_primary_rt && nb_runtime_mem_read(g_primary_rt, a, o, n, &g) == 0 && g == n ? 0 : -1; }
static int wrm(uint32_t a, const void* s, size_t n) { return g_primary_rt && nb_runtime_mem_write(g_primary_rt, a, s, n) == 0 ? 0 : -1; }

/* host_net_up(mac): the interface, with the wifi chip's address; DHCP starts */
static int hn_up(void* u, const wasm_val* a, int n, wasm_val* r) {
    (void)u;
    uint8_t mac[6];
    if (n != 1 || rd((uint32_t)a[0].v.i32, mac, 6)) { put(r, -1); return K_OK; }
    if (!g_up) {
        lwip_init();
        ip4_addr_t z; ip4_addr_set_zero(&z);
        netif_add(&g_netif, &z, &z, &z, NULL, netif_setup, ethernet_input);
        g_up = 1;
    } else dhcp_stop(&g_netif);
    memcpy(g_netif.hwaddr, mac, 6);
    netif_set_default(&g_netif);
    netif_set_up(&g_netif);
    netif_set_link_up(&g_netif);
    put(r, dhcp_start(&g_netif) == ERR_OK ? 0 : -2);
    return K_OK;
}
/* host_net_input(buf, n): a frame from wl_recv into lwIP */
static int hn_input(void* u, const wasm_val* a, int n, wasm_val* r) {
    (void)u;
    int len = n == 2 ? a[1].v.i32 : -1;
    if (!g_up || len < 14 || len > 1600) { put(r, -1); return K_OK; }
    struct pbuf* p = pbuf_alloc(PBUF_RAW, (u16_t)len, PBUF_POOL);
    uint8_t t[1600];
    if (!p || rd((uint32_t)a[0].v.i32, t, (size_t)len)) { if (p) pbuf_free(p); put(r, -1); return K_OK; }
    pbuf_take(p, t, (u16_t)len);
    if (g_netif.input(p, &g_netif) != ERR_OK) pbuf_free(p);
    put(r, 0);
    return K_OK;
}
/* host_net_output(out, max): the next frame for wl_send, its length (0: none) */
static int hn_output(void* u, const wasm_val* a, int n, wasm_val* r) {
    (void)u;
    if (n != 2 || !g_outc) { put(r, 0); return K_OK; }
    int len = g_outn[g_outh];
    if (a[1].v.i32 < 0) { put(r, -1); return K_OK; }   /* a negative room: refused */
    if (len > a[1].v.i32) len = a[1].v.i32;
    int rv = wrm((uint32_t)a[0].v.i32, g_outq[g_outh], (size_t)len) ? -1 : len;
    g_outh = (g_outh + 1) % OUTQ; g_outc--;
    put(r, rv);
    return K_OK;
}
/* host_net_poll(): the timers; 1 once there is an address, else 0 */
static int hn_poll(void* u, const wasm_val* a, int n, wasm_val* r) {
    (void)u; (void)a; (void)n;
    if (g_up) sys_check_timeouts();
    put(r, g_up && dhcp_supplied_address(&g_netif));
    return K_OK;
}
/* host_net_ip(which): 0 the address, 1 the gateway, 2 the netmask, 3 DNS
 * (as an i32, first octet lowest) */
static int hn_ip(void* u, const wasm_val* a, int n, wasm_val* r) {
    (void)u;
    uint32_t v = 0;
    if (g_up && n == 1) {
        int w = a[0].v.i32;
        if (w == 0) v = ip4_addr_get_u32(netif_ip4_addr(&g_netif));
        if (w == 1) v = ip4_addr_get_u32(netif_ip4_gw(&g_netif));
        if (w == 2) v = ip4_addr_get_u32(netif_ip4_netmask(&g_netif));
        if (w == 3) v = ip4_addr_get_u32(ip_2_ip4(dns_getserver(0)));
    }
    put(r, (int32_t)v);
    return K_OK;
}

/* ── TCP for modules ── */
#define NCONN 4
#define RXBUF 65536
typedef struct {
    struct tcp_pcb* pcb;
    int state;            /* 0 free, 1 resolving, 2 connecting, 3 open, 4 closed by peer, -1 failed */
    int failed_at;        /* the state it failed in (1 the name, 2 the connection) */
    char host[64];        /* for the log */
    uint16_t port;
    uint8_t rx[RXBUF];
    int rxh, rxn;
} conn;
static conn g_conn[NCONN];

/* lwIP's error codes in words (its own table, err.c, is not built) */
static const char* net_err(err_t e) {
    switch (e) {
        case ERR_OK: return "ok";
        case ERR_MEM: return "out of memory";
        case ERR_BUF: return "buffer error";
        case ERR_TIMEOUT: return "timed out";
        case ERR_RTE: return "no route to the host";
        case ERR_INPROGRESS: return "in progress";
        case ERR_VAL: return "bad value";
        case ERR_WOULDBLOCK: return "would block";
        case ERR_USE: return "address in use";
        case ERR_ALREADY: return "already connecting";
        case ERR_ISCONN: return "already connected";
        case ERR_CONN: return "not connected";
        case ERR_IF: return "network interface error";
        case ERR_ABRT: return "aborted";
        case ERR_RST: return "reset by the other end";
        case ERR_CLSD: return "closed";
        case ERR_ARG: return "bad argument";
        default: return "unknown error";
    }
}

/* What went wrong last, in words: said on serial and kept for
 * host_net_why, so the terminal can show it (the first tries on the Pi
 * are read off the screen). */
static char g_why[160];
/* the issuer of the top certificate the server sent, for the log when
 * it is refused (after a failed handshake Mbed TLS keeps no peer cert) */
static char g_vissuer[96];
static int g_vdepth;

static void net_say(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_why, sizeof g_why, fmt, ap);
    va_end(ap);
    printf("%s\n", g_why);
}
static void conn_fail(conn* c, const char* fmt, ...) {
    char m[120];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(m, sizeof m, fmt, ap);
    va_end(ap);
    c->failed_at = c->state > 0 ? c->state : c->failed_at;
    c->state = -1;
    net_say("[net] %s:%u: %s", c->host, (unsigned)c->port, m);
}

static err_t on_recv(void* arg, struct tcp_pcb* pcb, struct pbuf* p, err_t err) {
    conn* c = arg;
    (void)err;
    if (!p) { c->state = 4; return ERR_OK; }
    /* Not enough room: refused, and lwIP gives it again later (before,
     * what did not fit was acknowledged and thrown away). */
    if (RXBUF - c->rxn < (int)p->tot_len) return ERR_MEM;
    for (struct pbuf* q = p; q; q = q->next) {
        const uint8_t* d = q->payload;
        for (u16_t i = 0; i < q->len; i++) c->rx[(c->rxh + c->rxn++) % RXBUF] = d[i];
    }
    tcp_recved(pcb, p->tot_len);
    pbuf_free(p);
    return ERR_OK;
}
static void on_err(void* arg, err_t err) {
    conn* c = arg;
    c->pcb = NULL;
    conn_fail(c, "%s (%s)", c->state == 2 ? "could not connect" : "connection lost", net_err(err));
}
static err_t on_connected(void* arg, struct tcp_pcb* pcb, err_t err) {
    conn* c = arg; (void)pcb;
    if (err != ERR_OK) { conn_fail(c, "could not connect (%s)", net_err(err)); return ERR_OK; }
    c->state = 3;
    printf("[net] %s:%u: connected\n", c->host, (unsigned)c->port);
    return ERR_OK;
}
static void do_connect(conn* c, const ip_addr_t* ip) {
    c->pcb = tcp_new();
    if (!c->pcb) { conn_fail(c, "no memory for a connection"); return; }
    tcp_arg(c->pcb, c);
    tcp_recv(c->pcb, on_recv);
    tcp_err(c->pcb, on_err);
    c->state = 2;
    err_t e = tcp_connect(c->pcb, ip, c->port, on_connected);
    if (e != ERR_OK) conn_fail(c, "could not connect (%s)", net_err(e));
}
static void on_dns(const char* name, const ip_addr_t* ip, void* arg) {
    (void)name;
    conn* c = arg;
    if (!ip) {
        const ip_addr_t* d = dns_getserver(0);
        conn_fail(c, "name not found (asked the DNS server %s)", d ? ipaddr_ntoa(d) : "none");
        return;
    }
    printf("[net] %s is %s\n", c->host, ipaddr_ntoa(ip));
    do_connect(c, ip);
}
/* a connection to host:port started: its index, or < 0 */
static int conn_start(const char* host, int port) {
    int i = 0;
    while (i < NCONN && g_conn[i].state > 0 && g_conn[i].state < 4) i++;
    if (i == NCONN) return -2;
    conn* c = &g_conn[i];
    if (c->pcb) { tcp_abort(c->pcb); c->pcb = NULL; }
    g_why[0] = 0;                      /* this try's failure, if any */
    g_vissuer[0] = 0; g_vdepth = 0;
    c->rxh = c->rxn = 0; c->port = (uint16_t)port; c->state = 1; c->failed_at = 0;
    snprintf(c->host, sizeof c->host, "%s", host);
    ip_addr_t ip;
    err_t e = dns_gethostbyname(host, &ip, on_dns, c);
    if (e == ERR_OK) do_connect(c, &ip);
    else if (e != ERR_INPROGRESS) conn_fail(c, "name lookup could not start (%s)", net_err(e));
    return c->state < 0 ? -3 : i;
}
static int host_arg(const wasm_val* a, char* host, size_t max) {
    size_t g = 0;
    if (!g_up || !g_primary_rt ||
        nb_runtime_mem_read(g_primary_rt, (uint32_t)a[0].v.i32, (uint8_t*)host, max - 1, &g) != 0) return -1;
    host[max - 1] = 0;
    return 0;
}
/* host_tcp_open(host, port) -> handle (1..4) or < 0; connects in the background */
static int ht_open(void* u, const wasm_val* a, int n, wasm_val* r) {
    (void)u;
    char host[128] = { 0 };
    if (n != 2 || host_arg(a, host, sizeof host)) { put(r, -1); return K_OK; }
    int i = conn_start(host, a[1].v.i32);
    put(r, i < 0 ? i : i + 1);
    return K_OK;
}
static conn* handle(const wasm_val* a) { int h = a[0].v.i32 - 1; return h >= 0 && h < NCONN ? &g_conn[h] : NULL; }
/* host_tcp_state(h): 1 resolving, 2 connecting, 3 open, 4 closed by the other end, -1 failed */
static int ht_state(void* u, const wasm_val* a, int n, wasm_val* r) {
    (void)u; conn* c = n == 1 ? handle(a) : NULL;
    put(r, c ? c->state : -1);
    return K_OK;
}
/* host_tcp_write(h, buf, n) -> bytes taken (0: full now, try again), < 0 failed */
static int ht_write(void* u, const wasm_val* a, int n, wasm_val* r) {
    (void)u; conn* c = n == 3 ? handle(a) : NULL;
    if (!c || c->state != 3 || !c->pcb) { put(r, -1); return K_OK; }
    int len = a[2].v.i32, room = tcp_sndbuf(c->pcb);
    if (len > room) len = room;
    if (len > 4096) len = 4096;
    uint8_t t[4096];
    if (len <= 0) { put(r, 0); return K_OK; }
    if (rd((uint32_t)a[1].v.i32, t, (size_t)len) || tcp_write(c->pcb, t, (u16_t)len, TCP_WRITE_FLAG_COPY) != ERR_OK) { put(r, -1); return K_OK; }
    tcp_output(c->pcb);
    put(r, len);
    return K_OK;
}
/* host_tcp_read(h, out, max) -> bytes (0: none yet), -1 at the end (closed, nothing left) */
static int ht_read(void* u, const wasm_val* a, int n, wasm_val* r) {
    (void)u; conn* c = n == 3 ? handle(a) : NULL;
    if (!c) { put(r, -1); return K_OK; }
    int k = c->rxn < a[2].v.i32 ? c->rxn : a[2].v.i32;
    if (k > 4096) k = 4096;
    if (k <= 0) { put(r, (c->state == 4 || c->state < 0) ? -1 : 0); return K_OK; }
    uint8_t t[4096];
    for (int i = 0; i < k; i++) t[i] = c->rx[(c->rxh + i) % RXBUF];
    c->rxh = (c->rxh + k) % RXBUF; c->rxn -= k;
    put(r, wrm((uint32_t)a[1].v.i32, t, (size_t)k) ? -1 : k);
    return K_OK;
}
static int ht_close(void* u, const wasm_val* a, int n, wasm_val* r) {
    (void)u; conn* c = n == 1 ? handle(a) : NULL;
    if (c) {
        if (c->pcb) { tcp_arg(c->pcb, NULL); tcp_recv(c->pcb, NULL); tcp_err(c->pcb, NULL); if (tcp_close(c->pcb) != ERR_OK) tcp_abort(c->pcb); }
        c->pcb = NULL; c->state = 0;
    }
    put(r, 0);
    return K_OK;
}

/* ── TLS (Mbed TLS) over those connections ──
 * Polled like the rest: host_tls_state moves the handshake on and says
 * where it is; reads and writes say 0 when they must wait. The server's
 * certificate must chain to a root in net/ca_roots.c and name the host
 * (SNI and the name check); its dates are not checked (no clock). */
extern const char neos_ca_roots[];
extern const unsigned neos_ca_roots_len;
typedef struct {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config cfg;
    int used, done, err;
} tlsc;
static tlsc g_tls[NCONN];
static int tls_verify_cb(void* p, mbedtls_x509_crt* crt, int depth, uint32_t* flags) {
    (void)p; (void)flags;
    if (depth >= g_vdepth) {
        g_vdepth = depth;
        mbedtls_x509_dn_gets(g_vissuer, sizeof g_vissuer, &crt->issuer);
    }
    return 0;
}
static mbedtls_entropy_context g_entropy;
static mbedtls_ctr_drbg_context g_drbg;
static mbedtls_x509_crt g_roots;
static int g_tls_ready;

int mbedtls_hardware_poll(void* data, unsigned char* out, size_t len, size_t* olen) {
    (void)data;
    for (size_t i = 0; i < len; i += 4) {
        uint32_t v = arch_random32() ^ (uint32_t)pi_timer_us();
        for (size_t k = 0; k < 4 && i + k < len; k++) out[i + k] = (unsigned char)(v >> (8 * k));
    }
    *olen = len;
    return 0;
}
static int tls_ready(void) {
    if (g_tls_ready) return g_tls_ready > 0;
    mbedtls_entropy_init(&g_entropy);
    mbedtls_ctr_drbg_init(&g_drbg);
    mbedtls_x509_crt_init(&g_roots);
    g_tls_ready = -1;
    if (mbedtls_ctr_drbg_seed(&g_drbg, mbedtls_entropy_func, &g_entropy, (const unsigned char*)"NEos", 4) != 0) return 0;
    int bad = mbedtls_x509_crt_parse(&g_roots, (const unsigned char*)neos_ca_roots, neos_ca_roots_len);
    if (bad < 0) return 0;
    if (bad > 0) printf("[tls] %d root certificates could not be read\n", bad);
    g_tls_ready = 1;
    return 1;
}
static int bio_send(void* ctx, const unsigned char* b, size_t len) {
    conn* c = ctx;
    if (c->state != 3 || !c->pcb) return MBEDTLS_ERR_NET_CONN_RESET;
    size_t room = tcp_sndbuf(c->pcb);
    if (room == 0) return MBEDTLS_ERR_SSL_WANT_WRITE;
    if (len > room) len = room;
    if (tcp_write(c->pcb, b, (u16_t)len, TCP_WRITE_FLAG_COPY) != ERR_OK) return MBEDTLS_ERR_SSL_WANT_WRITE;
    tcp_output(c->pcb);
    return (int)len;
}
static int bio_recv(void* ctx, unsigned char* b, size_t len) {
    conn* c = ctx;
    if (!c->rxn) {
        if (c->state == 4) return 0;
        if (c->state < 0) return MBEDTLS_ERR_NET_CONN_RESET;
        return MBEDTLS_ERR_SSL_WANT_READ;
    }
    size_t k = (size_t)c->rxn < len ? (size_t)c->rxn : len;
    for (size_t i = 0; i < k; i++) b[i] = c->rx[(c->rxh + i) % RXBUF];
    c->rxh = (int)((c->rxh + k) % RXBUF); c->rxn -= (int)k;
    return (int)k;
}
static void tls_free(int i) {
    if (!g_tls[i].used) return;
    mbedtls_ssl_free(&g_tls[i].ssl);
    mbedtls_ssl_config_free(&g_tls[i].cfg);
    g_tls[i].used = 0;
}
/* host_tls_open(host, port) -> handle or < 0 */
static int hs_open(void* u, const wasm_val* a, int n, wasm_val* r) {
    (void)u;
    char host[128] = { 0 };
    if (n != 2 || host_arg(a, host, sizeof host) || !tls_ready()) { put(r, -1); return K_OK; }
    int i = conn_start(host, a[1].v.i32);
    if (i < 0) { put(r, i); return K_OK; }
    tlsc* t = &g_tls[i];
    tls_free(i);
    mbedtls_ssl_init(&t->ssl);
    mbedtls_ssl_config_init(&t->cfg);
    t->used = 1; t->done = 0; t->err = 0;
    if (mbedtls_ssl_config_defaults(&t->cfg, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT) ||
        (mbedtls_ssl_conf_authmode(&t->cfg, MBEDTLS_SSL_VERIFY_REQUIRED), 0) ||
        (mbedtls_ssl_conf_ca_chain(&t->cfg, &g_roots, NULL), 0) ||
        (mbedtls_ssl_conf_verify(&t->cfg, tls_verify_cb, NULL), 0) ||
        (mbedtls_ssl_conf_rng(&t->cfg, mbedtls_ctr_drbg_random, &g_drbg), 0) ||
        mbedtls_ssl_setup(&t->ssl, &t->cfg) || mbedtls_ssl_set_hostname(&t->ssl, host)) {
        tls_free(i); put(r, -4); return K_OK;
    }
    mbedtls_ssl_set_bio(&t->ssl, &g_conn[i], bio_send, bio_recv, NULL);
    put(r, i + 1);
    return K_OK;
}
static int tls_index(const wasm_val* a) { int i = a[0].v.i32 - 1; return i >= 0 && i < NCONN && g_tls[i].used ? i : -1; }
/* host_tls_state(h): 1 resolving, 2 connecting or in the handshake, 3 ready,
 * -1 failed (host_tls_error says why: Mbed TLS's code) */
static int hs_state(void* u, const wasm_val* a, int n, wasm_val* r) {
    (void)u;
    int i = n == 1 ? tls_index(a) : -1;
    if (i < 0) { put(r, -1); return K_OK; }
    tlsc* t = &g_tls[i];
    conn* c = &g_conn[i];
    if (t->err) { put(r, -1); return K_OK; }
    if (c->state < 0) { t->err = -1; put(r, -1); return K_OK; }
    if (c->state < 3) { put(r, c->state); return K_OK; }
    if (!t->done) {
        int e = mbedtls_ssl_handshake(&t->ssl);
        if (e == 0) {
            t->done = 1;
            printf("[tls] %s: secure (%s, %s)\n", c->host, mbedtls_ssl_get_version(&t->ssl),
                   mbedtls_ssl_get_ciphersuite(&t->ssl));
        } else if (e != MBEDTLS_ERR_SSL_WANT_READ && e != MBEDTLS_ERR_SSL_WANT_WRITE) {
            t->err = e;
            char why[100];
            mbedtls_strerror(e, why, sizeof why);
            uint32_t vf = mbedtls_ssl_get_verify_result(&t->ssl);
            if (e == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED && vf) {
                char vi[160];
                mbedtls_x509_crt_verify_info(vi, sizeof vi, "", vf);
                for (char* q = vi; *q; q++) if (*q == '\n') *q = ' ';
                net_say("[tls] %s: certificate refused: %s(top certificate issued by %s)", c->host, vi,
                        g_vissuer[0] ? g_vissuer : "?");
            } else {
                net_say("[tls] %s: handshake failed -0x%04x: %s", c->host, (unsigned)-e, why);
            }
            put(r, -1);
            return K_OK;
        }
    }
    put(r, t->done ? 3 : 2);
    return K_OK;
}
/* host_net_why(out, max) -> length: the last network failure in words
 * ("" if none yet), for the terminal */
static int hn_why(void* u, const wasm_val* a, int n, wasm_val* r) {
    (void)u;
    int len = (int)strlen(g_why);
    if (n != 2 || a[1].v.i32 <= 0) { put(r, -1); return K_OK; }
    if (len > a[1].v.i32 - 1) len = a[1].v.i32 - 1;
    char t[160];
    memcpy(t, g_why, (size_t)len);
    t[len] = 0;
    put(r, wrm((uint32_t)a[0].v.i32, (const uint8_t*)t, (size_t)len + 1) ? -1 : len);
    return K_OK;
}
static int hs_error(void* u, const wasm_val* a, int n, wasm_val* r) {
    (void)u;
    int i = n == 1 ? a[0].v.i32 - 1 : -1;
    put(r, i >= 0 && i < NCONN ? g_tls[i].err : 0);
    return K_OK;
}
static int hs_write(void* u, const wasm_val* a, int n, wasm_val* r) {
    (void)u;
    int i = n == 3 ? tls_index(a) : -1;
    if (i < 0 || !g_tls[i].done) { put(r, -1); return K_OK; }
    int len = a[2].v.i32 > 4096 ? 4096 : a[2].v.i32;
    uint8_t t[4096];
    if (len <= 0 || rd((uint32_t)a[1].v.i32, t, (size_t)len)) { put(r, len == 0 ? 0 : -1); return K_OK; }
    int e = mbedtls_ssl_write(&g_tls[i].ssl, t, (size_t)len);
    if (e == MBEDTLS_ERR_SSL_WANT_READ || e == MBEDTLS_ERR_SSL_WANT_WRITE) e = 0;
    else if (e < 0) { g_tls[i].err = e; e = -1; }
    put(r, e);
    return K_OK;
}
static int hs_read(void* u, const wasm_val* a, int n, wasm_val* r) {
    (void)u;
    int i = n == 3 ? tls_index(a) : -1;
    if (i < 0 || !g_tls[i].done) { put(r, -1); return K_OK; }
    int max = a[2].v.i32 > 4096 ? 4096 : a[2].v.i32;
    /* A negative max became SIZE_MAX for mbedtls_ssl_read: the server's
     * record (up to 16 KB) went into this 4 KB stack buffer. */
    if (max <= 0) { put(r, max < 0 ? -1 : 0); return K_OK; }
    uint8_t t[4096];
    int e = mbedtls_ssl_read(&g_tls[i].ssl, t, (size_t)max);
    if (e == MBEDTLS_ERR_SSL_WANT_READ || e == MBEDTLS_ERR_SSL_WANT_WRITE) e = 0;
    else if (e == 0 || e == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) e = -1;
    else if (e < 0) { g_tls[i].err = e; e = -1; }
    else if (wrm((uint32_t)a[1].v.i32, t, (size_t)e)) e = -1;
    put(r, e);
    return K_OK;
}
static int hs_close(void* u, const wasm_val* a, int n, wasm_val* r) {
    int i = n == 1 ? tls_index(a) : -1;
    if (i >= 0) {
        if (g_tls[i].done) mbedtls_ssl_close_notify(&g_tls[i].ssl);
        tls_free(i);
    }
    return ht_close(u, a, n, r);
}

int neos_net_register(kernel_t* k, void* sh) {
    wasm_type p4[4] = { WT_I32, WT_I32, WT_I32, WT_I32 };
    struct { const char* name; int np; native_fn fn; } f[] = {
        { "host_net_up", 1, hn_up }, { "host_net_input", 2, hn_input }, { "host_net_output", 2, hn_output },
        { "host_net_poll", 0, hn_poll }, { "host_net_ip", 1, hn_ip }, { "host_net_why", 2, hn_why },
        { "host_tcp_open", 2, ht_open }, { "host_tcp_state", 1, ht_state }, { "host_tcp_write", 3, ht_write },
        { "host_tcp_read", 3, ht_read }, { "host_tcp_close", 1, ht_close },
        { "host_tls_open", 2, hs_open }, { "host_tls_state", 1, hs_state }, { "host_tls_error", 1, hs_error },
        { "host_tls_write", 3, hs_write }, { "host_tls_read", 3, hs_read }, { "host_tls_close", 1, hs_close },
    };
    for (size_t i = 0; i < sizeof f / sizeof f[0]; i++)
        if (kernel_register_function(k, "host_sys", f[i].name, p4, f[i].np, WT_I32, f[i].fn, 0, sh) != K_OK) return -1;
    return 0;
}
