/* A small TCP server for modules, over ESP-IDF's lwIP sockets: what the
 * receive module (receive.nb) needs to take a module sent over wifi.
 * Registered as the module "espnet". Nothing here runs on its own and
 * nothing listens until a module asks:
 *   net_listen(port)        start listening (one listener; a second call
 *                           closes the first): its handle 1, < 0 failed
 *   net_accept(h)           a connection waiting: its handle (2), -1 none
 *                           yet (or one is already open: one at a time),
 *                           -2 h is not listening (closed, or expired)
 *   net_read(c, out, max)   bytes read (at most 4096), 0 none yet, -1 the
 *                           other end closed or it failed
 *   net_write(c, buf, n)    bytes taken (at most 4096), -1 failed
 *   net_close(h)            closes a connection, or the listener (and its
 *                           connection with it)
 *   net_addr(out, max)      this device's address as "A.B.C.D", its
 *                           length; 0 without one
 *   host_random()           32 random bits (esp_random: the hardware RNG,
 *                           truly random while the radio is on)
 * out and buf are addresses in the calling module's memory. Never blocks.
 *
 * THE LEASE: whatever is open is closed by itself when no module has
 * called any of these for LEASE_MS. The receive window calls them on
 * each tick while it is shown; closed (or swiped away, or the module
 * gone) it stops, and the watch stops listening within seconds. So the
 * watch listens only while someone is looking at the receive window.
 *
 * QEMU (CONFIG_NEOS_WATCH_QEMU): there is no wifi, but Espressif's QEMU
 * has the OpenCores Ethernet MAC (open_eth). The first net_listen brings
 * it up with DHCP from QEMU's user network (10.0.2.15); tools/neosq.sh
 * with NET=1 forwards the port from the computer running QEMU. */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lwip/sockets.h"
#include "kernel.h"
#include "nb_runtime.h"
#include "sdkconfig.h"
#if CONFIG_NEOS_WATCH_QEMU && CONFIG_ETH_USE_OPENETH
#include "esp_eth.h"
#endif

static const char *TAG = "net";

#define g_rt (*(nb_runtime **)kernel_ctx_slot())
#define LEASE_MS 5000
#define IO_MAX 4096

static int s_lsock = -1, s_csock = -1;       /* the listener, its connection */
static SemaphoreHandle_t s_mu;
static esp_timer_handle_t s_lease;
static int s_netif_up;
static int64_t s_asked;                      /* when a module last called */

static int ret(wasm_val *r, int32_t v)
{
    if (r) { r->t = WT_I32; r->v.i32 = v; }
    return K_OK;
}

static void close_conn(void)
{
    if (s_csock >= 0) { close(s_csock); s_csock = -1; }
}

static void close_all(void)
{
    close_conn();
    if (s_lsock >= 0) { close(s_lsock); s_lsock = -1; ESP_LOGI(TAG, "no longer listening"); }
}

/* no call for LEASE_MS: the window is gone; stop listening */
static void lease_end(void *arg)
{
    (void)arg;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    /* renewed while this waited for the lock: not yet */
    if (esp_timer_get_time() - s_asked >= (int64_t)LEASE_MS * 1000 - 100000) {
        if (s_lsock >= 0 || s_csock >= 0) ESP_LOGI(TAG, "not asked for %d ms", LEASE_MS);
        close_all();
    }
    xSemaphoreGive(s_mu);
}

/* each call renews the lease while something is open */
static void lease_renew(void)
{
    if (!s_lease) return;
    s_asked = esp_timer_get_time();
    esp_timer_stop(s_lease);
    if (s_lsock >= 0 || s_csock >= 0) esp_timer_start_once(s_lease, (uint64_t)LEASE_MS * 1000);
}

#if CONFIG_NEOS_WATCH_QEMU && CONFIG_ETH_USE_OPENETH
static void eth_up(void)
{
    static int done;
    if (done) return;
    done = 1;
    esp_netif_config_t cfg = ESP_NETIF_DEFAULT_ETH();
    esp_netif_t *netif = esp_netif_new(&cfg);
    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.autonego_timeout_ms = 100;
    esp_eth_mac_t *mac = esp_eth_mac_new_openeth(&mac_cfg);
    esp_eth_phy_t *phy = esp_eth_phy_new_dp83848(&phy_cfg);
    esp_eth_config_t ecfg = ETH_DEFAULT_CONFIG(mac, phy);
    esp_eth_handle_t eth = NULL;
    if (!netif || !mac || !phy || esp_eth_driver_install(&ecfg, &eth) != ESP_OK) {
        ESP_LOGE(TAG, "open_eth: not started");
        return;
    }
    esp_netif_attach(netif, esp_eth_new_netif_glue(eth));
    esp_eth_start(eth);
    ESP_LOGI(TAG, "open_eth started (QEMU's network; DHCP)");
}
#else
static void eth_up(void) {}
#endif

/* also port_tls.c's: the network interface up (QEMU: open_eth started) */
int port_net_up(void)
{
    if (s_netif_up) return 0;
    if (esp_netif_init() != ESP_OK) return -1;
    esp_err_t e = esp_event_loop_create_default();
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) return -1;
    eth_up();
    s_netif_up = 1;
    return 0;
}

static int nonblock(int s)
{
    int fl = fcntl(s, F_GETFL, 0);
    return fl < 0 ? -1 : fcntl(s, F_SETFL, fl | O_NONBLOCK);
}

static int f_listen(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    int port = n == 1 ? a[0].v.i32 : 0;
    if (port < 1 || port > 65535) return ret(r, -1);
    if (port_net_up()) return ret(r, -2);
    xSemaphoreTake(s_mu, portMAX_DELAY);
    close_all();
    int s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP), one = 1, rv = -3;
    struct sockaddr_in sa = { .sin_family = AF_INET, .sin_port = htons(port),
                              .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (s >= 0) {
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        if (bind(s, (struct sockaddr *)&sa, sizeof sa) == 0 && listen(s, 1) == 0 && nonblock(s) == 0) {
            s_lsock = s;
            rv = 1;
            ESP_LOGI(TAG, "listening on port %d", port);
        } else {
            ESP_LOGE(TAG, "listen on %d: errno %d", port, errno);
            close(s);
        }
    }
    lease_renew();
    xSemaphoreGive(s_mu);
    return ret(r, rv);
}

static int f_accept(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    int rv = -1;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    if (n != 1 || a[0].v.i32 != 1 || s_lsock < 0) rv = -2;
    else if (s_csock < 0) {
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        int c = accept(s_lsock, (struct sockaddr *)&from, &fl);
        if (c >= 0) {
            if (nonblock(c) == 0) {
                s_csock = c;
                rv = 2;
                ESP_LOGI(TAG, "a connection from %s", inet_ntoa(from.sin_addr));
            } else close(c);
        }
    }
    lease_renew();
    xSemaphoreGive(s_mu);
    return ret(r, rv);
}

static int f_read(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    static uint8_t buf[IO_MAX];
    int rv = -1;
    if (n != 3 || a[0].v.i32 != 2) return ret(r, -1);
    int max = a[2].v.i32 < IO_MAX ? a[2].v.i32 : IO_MAX;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    if (s_csock >= 0 && max > 0) {
        int k = recv(s_csock, buf, max, MSG_DONTWAIT);
        if (k > 0) rv = g_rt && nb_runtime_mem_write(g_rt, (uint32_t)a[1].v.i32, buf, k) == 0 ? k : -1;
        else if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) rv = 0;
    }
    lease_renew();
    xSemaphoreGive(s_mu);
    return ret(r, rv);
}

static int f_write(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    static uint8_t buf[IO_MAX];
    size_t got = 0;
    int rv = -1;
    if (n != 3 || a[0].v.i32 != 2) return ret(r, -1);
    int len = a[2].v.i32 < IO_MAX ? a[2].v.i32 : IO_MAX;
    if (len <= 0) return ret(r, 0);
    xSemaphoreTake(s_mu, portMAX_DELAY);
    if (s_csock >= 0 && g_rt && nb_runtime_mem_read(g_rt, (uint32_t)a[1].v.i32, buf, len, &got) == 0
        && got == (size_t)len) {
        int k = send(s_csock, buf, len, MSG_DONTWAIT);
        rv = k >= 0 ? k : (errno == EAGAIN || errno == EWOULDBLOCK) ? 0 : -1;
    }
    lease_renew();
    xSemaphoreGive(s_mu);
    return ret(r, rv);
}

static int f_close(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    if (n == 1 && a[0].v.i32 == 2) close_conn();
    if (n == 1 && a[0].v.i32 == 1) close_all();
    lease_renew();
    xSemaphoreGive(s_mu);
    return ret(r, 0);
}

/* this device's address as "A.B.C.D" into t (16 bytes): its length, 0
 * without one (port_tls.c asks too, to wait for QEMU's DHCP) */
int port_net_addr(char *t)
{
    static const char *keys[] = { "WIFI_STA_DEF", "ETH_DEF" };
    if (!s_netif_up) return 0;
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++) {
        esp_netif_t *nf = esp_netif_get_handle_from_ifkey(keys[i]);
        esp_netif_ip_info_t ip;
        if (!nf || esp_netif_get_ip_info(nf, &ip) != ESP_OK || ip.ip.addr == 0) continue;
        return snprintf(t, 16, IPSTR, IP2STR(&ip.ip));
    }
    return 0;
}

static int f_addr(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    char t[16];
    if (n != 2 || !g_rt) return ret(r, 0);
    int len = port_net_addr(t);
    if (len <= 0) return ret(r, 0);
    if (len > a[1].v.i32) len = a[1].v.i32;
    if (len < 0 || nb_runtime_mem_write(g_rt, (uint32_t)a[0].v.i32, (const uint8_t *)t, len) != 0) return ret(r, 0);
    return ret(r, len);
}

static int f_random(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u; (void)a; (void)n;
    return ret(r, (int32_t)esp_random());
}

void port_net_register(kernel_t *k)
{
    static const wasm_type p[3] = { WT_I32, WT_I32, WT_I32 };
    static const struct { const char *name; int np; native_fn fn; } f[] = {
        { "net_listen", 1, f_listen }, { "net_accept", 1, f_accept }, { "net_read", 3, f_read },
        { "net_write", 3, f_write }, { "net_close", 1, f_close }, { "net_addr", 2, f_addr },
        { "host_random", 0, f_random },
    };
    const esp_timer_create_args_t ta = { .callback = lease_end, .name = "net_lease" };
    s_mu = xSemaphoreCreateMutex();
    if (!s_mu || esp_timer_create(&ta, &s_lease) != ESP_OK) goto fail;
    if (kernel_register_module(k, "espnet", MODULE_DRIVER_INPROC, NULL) != K_OK) goto fail;
    for (size_t i = 0; i < sizeof f / sizeof f[0]; i++)
        if (kernel_register_function(k, "espnet", f[i].name, p, f[i].np, WT_I32, f[i].fn, 0, NULL) != K_OK)
            goto fail;
    if (kernel_mark_ready(k, "espnet") == K_OK) return;
fail:
    ESP_LOGE(TAG, "espnet: not registered (the receive window cannot listen)");
}
