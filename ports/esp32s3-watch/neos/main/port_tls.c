/* TCP and TLS for modules on the watch: the same host functions the Pi's
 * kernel gives in net/neos_net.c, so a module such as the agent
 * (claudeapi.nb) reaches https://api.anthropic.com from the watch as it
 * does from the Pi. Here ESP-IDF's lwIP (its sockets) carries the bytes
 * and Mbed TLS does TLS, with ESP-IDF's certificate bundle for the roots.
 *
 *   host_tcp_open(host, port)   a handle (1..4) or < 0; the name is looked
 *                               up here (that waits), the connection goes
 *                               on in the background
 *   host_tcp_state(h)           1 resolving, 2 connecting, 3 open, 4 closed
 *                               by the other end, -1 failed
 *   host_tcp_write(h, buf, n)   bytes taken (0: full now, try again), < 0
 *                               failed
 *   host_tcp_read(h, out, max)  bytes (0: none yet), -1 at the end
 *   host_tcp_close(h)
 *   host_tls_open(host, port)   as host_tcp_open, then TLS over it
 *   host_tls_state(h)           1 resolving, 2 connecting or in the
 *                               handshake, 3 ready, -1 failed
 *   host_tls_error(h)           Mbed TLS's code for the failure (0 none)
 *   host_tls_write / _read / _close   as the TCP ones
 *   host_net_why(out, max)      the last failure in words (as the Pi's)
 * host, buf and out are addresses in the calling module's memory. At most
 * 4 connections. Reads and writes never wait; the handshake moves on each
 * time host_tls_state is asked (the agent asks every 50 ms). A connection
 * not open or not through its handshake in CONNECT_MS fails.
 *
 * The functions are registered in the module "host_sys", as on the Pi:
 * the shell binds these names to host_sys for every module (its shared
 * host bindings), so any other module name would not be reached.
 *
 * QEMU (CONFIG_NEOS_WATCH_QEMU): no wifi; the network is open_eth on
 * QEMU's user network (port_net.c brings it up), so an open there first
 * starts it and waits for DHCP's address. */
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <fcntl.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include "lwip/dns.h"
#include "mbedtls/ssl.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/error.h"
#include "mbedtls/x509_crt.h"
#include "esp_crt_bundle.h"
#include "kernel.h"
#include "nb_runtime.h"
#include "sdkconfig.h"

static const char *TAG = "tls";

#define g_rt (*(nb_runtime **)kernel_ctx_slot())
#define NCONN 4
#define IO_MAX 4096
#define CONNECT_MS 30000

int port_net_up(void);
int port_net_addr(char *t);
int port_wifi_has_ip(void);
/* the bundle's own check (esp_crt_bundle.c), called from ours */
int esp_crt_verify_callback(void *buf, mbedtls_x509_crt *const crt, const int depth, uint32_t *const flags);

typedef struct {
    int state;            /* 0 free, 1 resolving, 2 connecting, 3 open, 4 closed by peer, -1 failed */
    int sock;
    int tls;              /* 1: TLS over it */
    int ssl_set;          /* the Mbed TLS context and config are made */
    int done;             /* the handshake is through */
    int err;              /* Mbed TLS's code, or -1 */
    int64_t until;        /* open and through the handshake by then (us) */
    char host[64];
    uint16_t port;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config cfg;
} conn;
static conn s_conn[NCONN];

static char s_why[160];      /* the last failure in words, for host_net_why */
static char s_vissuer[96];   /* the top certificate's issuer, for the log */
static int s_vdepth;

static mbedtls_entropy_context s_entropy;
static mbedtls_ctr_drbg_context s_drbg;
static int s_rng;            /* 0 not yet, 1 seeded, -1 could not */

static int ret(wasm_val *r, int32_t v)
{
    if (r) { r->t = WT_I32; r->v.i32 = v; }
    return K_OK;
}

static void net_say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_why, sizeof s_why, fmt, ap);
    va_end(ap);
    printf("%s\n", s_why);
}

static void conn_fail(conn *c, const char *fmt, ...)
{
    char m[120];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(m, sizeof m, fmt, ap);
    va_end(ap);
    c->state = -1;
    if (c->sock >= 0) { close(c->sock); c->sock = -1; }   /* reads and writes now fail */
    net_say("[net] %s:%u: %s", c->host, (unsigned)c->port, m);
}

/* the NUL-terminated text at address a, at most max-1 (the module's
 * memory may end before max) */
static int arg_str(int32_t a, char *out, size_t max)
{
    memset(out, 0, max);
    if (!g_rt) return -1;
    for (size_t i = 0; i + 1 < max; i++) {
        uint8_t ch;
        size_t got = 0;
        if (nb_runtime_mem_read(g_rt, (uint32_t)a + i, &ch, 1, &got) != 0 || got != 1) return i ? (int)i : -1;
        if (!ch) return (int)i;
        out[i] = (char)ch;
    }
    return (int)strlen(out);
}

static int mem_out(int32_t a, const void *s, size_t n)
{
    return g_rt && nb_runtime_mem_write(g_rt, (uint32_t)a, s, n) == 0 ? 0 : -1;
}

static int mem_in(int32_t a, void *o, size_t n)
{
    size_t got = 0;
    return g_rt && nb_runtime_mem_read(g_rt, (uint32_t)a, o, n, &got) == 0 && got == n ? 0 : -1;
}

/* an address to send from: wifi joined (the watch), DHCP done (QEMU) */
static int net_ready(void)
{
#if CONFIG_NEOS_WATCH_QEMU
    char t[16];
    if (port_net_up()) return 0;
    for (int i = 0; i < 80 && port_net_addr(t) <= 0; i++) vTaskDelay(pdMS_TO_TICKS(100));
    return port_net_addr(t) > 0;
#else
    return port_wifi_has_ip();
#endif
}

static void conn_free(conn *c)
{
    if (c->ssl_set) {
        mbedtls_ssl_free(&c->ssl);
        mbedtls_ssl_config_free(&c->cfg);
        c->ssl_set = 0;
    }
    if (c->sock >= 0) { close(c->sock); c->sock = -1; }
    c->state = 0;
    c->done = 0;
    c->tls = 0;
}

/* a connection to host:port started: its index, or < 0. The name is
 * looked up here (lwIP's DNS, which gives up by itself); the connection
 * itself goes on without waiting. */
static int conn_start(const char *host, int port)
{
    int i = 0;
    while (i < NCONN && s_conn[i].state > 0 && s_conn[i].state < 4) i++;
    if (i == NCONN) return -2;
    conn *c = &s_conn[i];
    conn_free(c);
    s_why[0] = 0;                      /* this try's failure, if any */
    s_vissuer[0] = 0; s_vdepth = 0;
    c->port = (uint16_t)port; c->state = 1; c->err = 0;
    c->until = esp_timer_get_time() + (int64_t)CONNECT_MS * 1000;
    snprintf(c->host, sizeof c->host, "%s", host);
    if (port < 1 || port > 65535) { conn_fail(c, "bad port"); return -3; }
    if (!net_ready()) { conn_fail(c, "no network address (wifi not joined)"); return -3; }

    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *res = NULL;
    char ps[8];
    snprintf(ps, sizeof ps, "%d", port);
    if (getaddrinfo(host, ps, &hints, &res) != 0 || !res) {
        const ip_addr_t *d = dns_getserver(0);
        conn_fail(c, "name not found (asked the DNS server %s)", d && !ip_addr_isany(d) ? ipaddr_ntoa(d) : "none");
        if (res) freeaddrinfo(res);
        return -3;
    }
    struct sockaddr_in sa;
    memcpy(&sa, res->ai_addr, sizeof sa);
    freeaddrinfo(res);
    printf("[net] %s is %s\n", c->host, inet_ntoa(sa.sin_addr));

    c->sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int fl = c->sock >= 0 ? fcntl(c->sock, F_GETFL, 0) : -1;
    if (fl < 0 || fcntl(c->sock, F_SETFL, fl | O_NONBLOCK) < 0) {
        conn_fail(c, "no socket (errno %d)", errno);
        return -3;
    }
    c->state = 2;
    if (connect(c->sock, (struct sockaddr *)&sa, sizeof sa) == 0) {
        c->state = 3;
        printf("[net] %s:%u: connected\n", c->host, (unsigned)c->port);
    } else if (errno != EINPROGRESS) {
        conn_fail(c, "could not connect (%s)", strerror(errno));
        return -3;
    }
    return i;
}

/* the connection moved on: connected, timed out, or closed by the other end */
static void conn_poll(conn *c)
{
    if (c->state == 2) {
        fd_set ws;
        struct timeval tv = { 0, 0 };
        FD_ZERO(&ws);
        FD_SET(c->sock, &ws);
        if (select(c->sock + 1, NULL, &ws, NULL, &tv) > 0) {
            int e = 0;
            socklen_t len = sizeof e;
            if (getsockopt(c->sock, SOL_SOCKET, SO_ERROR, &e, &len) < 0) e = errno;
            if (e) { conn_fail(c, "could not connect (%s)", strerror(e)); return; }
            c->state = 3;
            printf("[net] %s:%u: connected\n", c->host, (unsigned)c->port);
        } else if (esp_timer_get_time() > c->until) {
            conn_fail(c, "could not connect (timed out)");
        }
    } else if (c->state == 3 && !c->tls) {
        uint8_t b;
        if (recv(c->sock, &b, 1, MSG_PEEK | MSG_DONTWAIT) == 0) c->state = 4;
    }
}

static conn *handle(const wasm_val *a)
{
    int h = a[0].v.i32 - 1;
    return h >= 0 && h < NCONN ? &s_conn[h] : NULL;
}

/* host_tcp_open(host, port) -> handle (1..4) or < 0 */
static int ht_open(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    char host[128];
    if (n != 2 || arg_str(a[0].v.i32, host, sizeof host) < 1) return ret(r, -1);
    int i = conn_start(host, a[1].v.i32);
    return ret(r, i < 0 ? i : i + 1);
}

/* host_tcp_state(h): 1 resolving, 2 connecting, 3 open, 4 closed by the other end, -1 failed */
static int ht_state(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    conn *c = n == 1 ? handle(a) : NULL;
    if (!c || c->tls) return ret(r, -1);
    conn_poll(c);
    return ret(r, c->state);
}

/* host_tcp_write(h, buf, n) -> bytes taken (0: full now, try again), < 0 failed */
static int ht_write(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    static uint8_t t[IO_MAX];
    conn *c = n == 3 ? handle(a) : NULL;
    if (!c || c->tls) return ret(r, -1);
    conn_poll(c);
    if (c->state != 3) return ret(r, -1);
    int len = a[2].v.i32 > IO_MAX ? IO_MAX : a[2].v.i32;
    if (len <= 0) return ret(r, len == 0 ? 0 : -1);
    if (mem_in(a[1].v.i32, t, (size_t)len)) return ret(r, -1);
    int k = send(c->sock, t, len, MSG_DONTWAIT);
    if (k >= 0) return ret(r, k);
    if (errno == EAGAIN || errno == EWOULDBLOCK) return ret(r, 0);
    conn_fail(c, "connection lost (%s)", strerror(errno));
    return ret(r, -1);
}

/* host_tcp_read(h, out, max) -> bytes (0: none yet), -1 at the end (closed, nothing left) */
static int ht_read(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    static uint8_t t[IO_MAX];
    conn *c = n == 3 ? handle(a) : NULL;
    if (!c || c->tls) return ret(r, -1);
    if (c->state == 2) conn_poll(c);
    if (c->state != 3) return ret(r, c->state == 1 || c->state == 2 ? 0 : -1);
    int max = a[2].v.i32 > IO_MAX ? IO_MAX : a[2].v.i32;
    if (max <= 0) return ret(r, max < 0 ? -1 : 0);
    int k = recv(c->sock, t, max, MSG_DONTWAIT);
    if (k > 0) return ret(r, mem_out(a[1].v.i32, t, (size_t)k) ? -1 : k);
    if (k == 0) { c->state = 4; return ret(r, -1); }
    if (errno == EAGAIN || errno == EWOULDBLOCK) return ret(r, 0);
    conn_fail(c, "connection lost (%s)", strerror(errno));
    return ret(r, -1);
}

static int ht_close(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    conn *c = n == 1 ? handle(a) : NULL;
    if (c && c->state) conn_free(c);
    return ret(r, 0);
}

/* ── TLS (Mbed TLS) over those connections ── */

/* records the top certificate's issuer, then the bundle's own check. A
 * certificate the bundle refuses stays marked "not trusted" and the
 * handshake fails with Mbed TLS's verify result (so the log says why, as
 * on the Pi), not with the bundle's bare "fatal error". */
static int tls_verify_cb(void *p, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
    if (depth >= s_vdepth) {
        s_vdepth = depth;
        mbedtls_x509_dn_gets(s_vissuer, sizeof s_vissuer, &crt->issuer);
    }
    if (esp_crt_verify_callback(p, crt, depth, flags) != 0) *flags |= MBEDTLS_X509_BADCERT_NOT_TRUSTED;
    return 0;
}

static int rng_ready(void)
{
    if (s_rng) return s_rng > 0;
    mbedtls_entropy_init(&s_entropy);
    mbedtls_ctr_drbg_init(&s_drbg);
    s_rng = mbedtls_ctr_drbg_seed(&s_drbg, mbedtls_entropy_func, &s_entropy,
                                  (const unsigned char *)"NEos", 4) == 0 ? 1 : -1;
    if (s_rng < 0) ESP_LOGE(TAG, "the random number generator did not start");
    return s_rng > 0;
}

static int bio_send(void *ctx, const unsigned char *b, size_t len)
{
    conn *c = ctx;
    int k = send(c->sock, b, len, MSG_DONTWAIT);
    if (k >= 0) return k;
    if (errno == EAGAIN || errno == EWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_WRITE;
    return MBEDTLS_ERR_NET_SEND_FAILED;
}

static int bio_recv(void *ctx, unsigned char *b, size_t len)
{
    conn *c = ctx;
    int k = recv(c->sock, b, len, MSG_DONTWAIT);
    if (k >= 0) return k;                    /* 0: the other end closed */
    if (errno == EAGAIN || errno == EWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_READ;
    return MBEDTLS_ERR_NET_RECV_FAILED;
}

/* host_tls_open(host, port) -> handle or < 0 */
static int hs_open(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    char host[128];
    if (n != 2 || arg_str(a[0].v.i32, host, sizeof host) < 1 || !rng_ready()) return ret(r, -1);
    int i = conn_start(host, a[1].v.i32);
    if (i < 0) return ret(r, i);
    conn *c = &s_conn[i];
    c->tls = 1;
    mbedtls_ssl_init(&c->ssl);
    mbedtls_ssl_config_init(&c->cfg);
    c->ssl_set = 1;
    if (mbedtls_ssl_config_defaults(&c->cfg, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0
        || esp_crt_bundle_attach(&c->cfg) != ESP_OK) {
        conn_free(c);
        return ret(r, -4);
    }
    mbedtls_ssl_conf_authmode(&c->cfg, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_verify(&c->cfg, tls_verify_cb, NULL);
    mbedtls_ssl_conf_rng(&c->cfg, mbedtls_ctr_drbg_random, &s_drbg);
    if (mbedtls_ssl_setup(&c->ssl, &c->cfg) != 0 || mbedtls_ssl_set_hostname(&c->ssl, host) != 0) {
        conn_free(c);
        return ret(r, -4);
    }
    mbedtls_ssl_set_bio(&c->ssl, c, bio_send, bio_recv, NULL);
    return ret(r, i + 1);
}

static conn *tls_handle(const wasm_val *a)
{
    conn *c = handle(a);
    return c && c->tls && c->ssl_set ? c : NULL;
}

/* host_tls_state(h): 1 resolving, 2 connecting or in the handshake, 3 ready,
 * -1 failed (host_tls_error says why: Mbed TLS's code) */
static int hs_state(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    conn *c = n == 1 ? tls_handle(a) : NULL;
    if (!c) return ret(r, -1);
    if (c->err) return ret(r, -1);
    conn_poll(c);
    if (c->state < 0) { c->err = -1; return ret(r, -1); }
    if (c->state < 3) return ret(r, c->state);
    if (!c->done) {
        int e = mbedtls_ssl_handshake(&c->ssl);
        if (e == 0) {
            c->done = 1;
            printf("[tls] %s: secure (%s, %s)\n", c->host, mbedtls_ssl_get_version(&c->ssl),
                   mbedtls_ssl_get_ciphersuite(&c->ssl));
        } else if (e == MBEDTLS_ERR_SSL_WANT_READ || e == MBEDTLS_ERR_SSL_WANT_WRITE) {
            if (esp_timer_get_time() > c->until) {
                c->err = MBEDTLS_ERR_SSL_TIMEOUT;
                c->state = -1;
                net_say("[tls] %s: handshake failed: no answer in %d s", c->host, CONNECT_MS / 1000);
                return ret(r, -1);
            }
        } else {
            c->err = e;
            c->state = -1;
            char why[100];
            mbedtls_strerror(e, why, sizeof why);
            uint32_t vf = mbedtls_ssl_get_verify_result(&c->ssl);
            if (e == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED && vf) {
                char vi[160];
                mbedtls_x509_crt_verify_info(vi, sizeof vi, "", vf);
                for (char *q = vi; *q; q++) if (*q == '\n') *q = ' ';
                net_say("[tls] %s: certificate refused: %s(top certificate issued by %s)", c->host, vi,
                        s_vissuer[0] ? s_vissuer : "?");
            } else {
                net_say("[tls] %s: handshake failed -0x%04x: %s", c->host, (unsigned)-e, why);
            }
            return ret(r, -1);
        }
    }
    return ret(r, c->done ? 3 : 2);
}

/* host_net_why(out, max) -> length: the last network failure in words
 * ("" if none yet), for the terminal */
static int hn_why(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    if (n != 2 || a[1].v.i32 <= 0) return ret(r, -1);
    int len = (int)strlen(s_why);
    if (len > a[1].v.i32 - 1) len = a[1].v.i32 - 1;
    char t[sizeof s_why];
    memcpy(t, s_why, (size_t)len);
    t[len] = 0;
    return ret(r, mem_out(a[0].v.i32, t, (size_t)len + 1) ? -1 : len);
}

static int hs_error(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    conn *c = n == 1 ? handle(a) : NULL;
    return ret(r, c && c->tls ? c->err : 0);
}

static int hs_write(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    static uint8_t t[IO_MAX];
    conn *c = n == 3 ? tls_handle(a) : NULL;
    if (!c || !c->done || c->err) return ret(r, -1);
    int len = a[2].v.i32 > IO_MAX ? IO_MAX : a[2].v.i32;
    if (len <= 0) return ret(r, len == 0 ? 0 : -1);
    if (mem_in(a[1].v.i32, t, (size_t)len)) return ret(r, -1);
    int e = mbedtls_ssl_write(&c->ssl, t, (size_t)len);
    if (e == MBEDTLS_ERR_SSL_WANT_READ || e == MBEDTLS_ERR_SSL_WANT_WRITE) e = 0;
    else if (e < 0) { c->err = e; e = -1; }
    return ret(r, e);
}

static int hs_read(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    static uint8_t t[IO_MAX];
    conn *c = n == 3 ? tls_handle(a) : NULL;
    if (!c || !c->done || c->err) return ret(r, -1);
    int max = a[2].v.i32 > IO_MAX ? IO_MAX : a[2].v.i32;
    if (max <= 0) return ret(r, max < 0 ? -1 : 0);
    int e = mbedtls_ssl_read(&c->ssl, t, (size_t)max);
    if (e == MBEDTLS_ERR_SSL_WANT_READ || e == MBEDTLS_ERR_SSL_WANT_WRITE) e = 0;
    else if (e == 0 || e == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || e == MBEDTLS_ERR_SSL_CONN_EOF) {
        c->state = 4;
        e = -1;
    }
    else if (e < 0) { c->err = e; e = -1; }
    else if (mem_out(a[1].v.i32, t, (size_t)e)) e = -1;
    return ret(r, e);
}

static int hs_close(void *u, const wasm_val *a, int n, wasm_val *r)
{
    conn *c = n == 1 ? tls_handle(a) : NULL;
    if (c && c->done && !c->err && c->state == 3) mbedtls_ssl_close_notify(&c->ssl);
    return ht_close(u, a, n, r);
}

void port_tls_register(kernel_t *k)
{
    static const wasm_type p[3] = { WT_I32, WT_I32, WT_I32 };
    static const struct { const char *name; int np; native_fn fn; } f[] = {
        { "host_net_why", 2, hn_why },
        { "host_tcp_open", 2, ht_open }, { "host_tcp_state", 1, ht_state }, { "host_tcp_write", 3, ht_write },
        { "host_tcp_read", 3, ht_read }, { "host_tcp_close", 1, ht_close },
        { "host_tls_open", 2, hs_open }, { "host_tls_state", 1, hs_state }, { "host_tls_error", 1, hs_error },
        { "host_tls_write", 3, hs_write }, { "host_tls_read", 3, hs_read }, { "host_tls_close", 1, hs_close },
    };
    for (int i = 0; i < NCONN; i++) s_conn[i].sock = -1;
    for (size_t i = 0; i < sizeof f / sizeof f[0]; i++)
        if (kernel_register_function(k, "host_sys", f[i].name, p, f[i].np, WT_I32, f[i].fn, 0, NULL) != K_OK) {
            ESP_LOGE(TAG, "%s: not registered (no TCP or TLS for modules)", f[i].name);
            return;
        }
}
