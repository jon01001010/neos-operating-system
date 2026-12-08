/* Wifi on the watch: the wl_* and ip_* functions wifi.nb calls, answered
 * by ESP-IDF's wifi (the ESP32-S3's own radio) in place of the Pi's
 * cyw43.nb and ip.nb. Registered as the module "espwifi"; wifi.nb is the
 * same module on both (it knows no chip). The join itself is the one in
 * attic/watch/watch-os-v0/main/wifi.c, asked for at run time instead of Kconfig.
 *
 * The contract (cyw43.nb and ip.nb):
 *   wl_probe()          17221 (the chip answers)
 *   wl_start()          1 ready (state 2), negative: the step that failed
 *   wl_scan()           networks found (blocks), strongest first, at most
 *                       24; -1 not started, -3 the scan was refused
 *   wl_join(ssid, pass) 1 linked (state 3), 0 not (wrong password, no
 *                       answer in 15 s), -1 not started, -2 bad lengths
 *   wl_state()          0 off, 1 the chip answers, 2 running, 3 linked
 *   wl_net_count/_name(i, out, n)/_rssi(i)/_chan(i)  the last scan
 *   ip_start()          1 once DHCP gave an address (waits up to 15 s)
 *   ip_state()          1 with an address
 *   ip_text(out, max)   "A.B.C.D" (no NUL), its length; 0 without one
 *   ip_pump(ms)         waits ms (at most 1000) and answers as ip_state: on
 *                       the Pi it moves lwIP on; here ESP-IDF's lwIP runs
 *                       in its own task, so a module waiting on the
 *                       network (claudeapi.nb) only lets it run
 * str and out arguments are addresses in the calling module's memory.
 *
 *
 * The time (clocksync's plan): once wifi has an address, ESP-IDF's SNTP
 * client asks pool.ntp.org (then every hour, its default). This module
 * also answers
 *   host_time_unix()    seconds since 1970 (UTC), 0 until a server answered
 *   host_time_ok()      1 once it has
 * and the clock module turns that into the local time (its footer's tz).
 *
 * QEMU has no wifi: the QEMU build answers with three made-up networks;
 * the password "neosneos" joins (address 10.0.2.15), any other is
 * refused. That tests the window and the keyboard, not the radio. The
 * join also sets a made-up time (2026-11-30 20:00 UTC, then running). */
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "kernel.h"
#include "nb_runtime.h"
#include <time.h>
#include "sdkconfig.h"
#include "esp_timer.h"
#include <strings.h>
#include "mbedtls/pkcs5.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#if !CONFIG_NEOS_WATCH_QEMU
#include "freertos/event_groups.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "nvs_flash.h"
#include "esp_sntp.h"
#endif

static const char *TAG = "wifi";

#define g_rt (*(nb_runtime **)kernel_ctx_slot())
#define NET_MAX 24
#define WAIT_MS 15000

typedef struct { char name[33]; int rssi, chan; } net_t;
static net_t s_net[NET_MAX];
static int s_nnet, s_state;
static uint32_t s_ip;                        /* the address, network order */
#define TIME_KNOWN 1700000000                /* any time before 2023 is not set */

static int ret(wasm_val *r, int32_t v)
{
    if (r) { r->t = WT_I32; r->v.i32 = v; }
    return K_OK;
}

/* a str argument: the NUL-terminated text at address a, at most max-1 */
static int arg_str(int32_t a, char *out, size_t max)
{
    size_t got = 0;
    memset(out, 0, max);
    if (!g_rt) return -1;
    /* read what is there (the module's memory may end before max) */
    for (size_t i = 0; i + 1 < max; i++) {
        uint8_t c;
        if (nb_runtime_mem_read(g_rt, (uint32_t)a + i, &c, 1, &got) != 0 || got != 1) return -1;
        if (!c) return (int)i;
        out[i] = (char)c;
    }
    return (int)strlen(out);
}

static int put_out(int32_t a, const void *s, size_t n)
{
    return g_rt && nb_runtime_mem_write(g_rt, (uint32_t)a, s, n) == 0 ? 0 : -1;
}

static void sort_nets(void)
{
    for (int i = 1; i < s_nnet; i++)
        for (int j = i; j > 0 && s_net[j].rssi > s_net[j - 1].rssi; j--) {
            net_t t = s_net[j]; s_net[j] = s_net[j - 1]; s_net[j - 1] = t;
        }
}

#if CONFIG_NEOS_WATCH_QEMU
static int64_t s_fake_t0;
static int radio_start(void) { return 1; }
static int radio_scan(void)
{
    static const net_t fake[] = { { "home", -48, 6 }, { "neighbour", -71, 11 }, { "cafe guest", -80, 1 } };
    s_nnet = 3;
    memcpy(s_net, fake, sizeof fake);
    return s_nnet;
}
static int radio_join(const char *ssid, const char *pass)
{
    /* "neosneos", or its key in hex (as wifi.nb saves it): the key is
     * worked out here with mbedtls, so a saved key is checked for real */
    if (strcmp(pass, "neosneos")) {
        unsigned char pmk[32];
        char hex[65];
        if (strlen(pass) != 64) return 0;
        if (mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA1, (const unsigned char *)"neosneos", 8,
                (const unsigned char *)ssid, strlen(ssid), 4096, 32, pmk) != 0) return 0;
        for (int i = 0; i < 32; i++) sprintf(hex + 2 * i, "%02x", pmk[i]);
        if (strcasecmp(hex, pass)) return 0;
    }
    s_ip = 10u | 0u << 8 | 2u << 16 | 15u << 24;
    s_fake_t0 = 1796068800 - (int64_t)(esp_timer_get_time() / 1000000);
    return 1;
}
static int64_t time_now(void)
{
    return s_fake_t0 ? s_fake_t0 + esp_timer_get_time() / 1000000 : 0;
}
static int radio_ip_wait(void) { return s_ip != 0; }
#else
#define BIT_LINK  BIT0
#define BIT_IP    BIT1
#define BIT_FAIL  BIT2
static EventGroupHandle_t s_ev;
static int s_up;

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        xEventGroupSetBits(s_ev, BIT_LINK);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = data;
        ESP_LOGW(TAG, "not linked (reason %d)", d ? d->reason : -1);
        xEventGroupClearBits(s_ev, BIT_LINK | BIT_IP);
        xEventGroupSetBits(s_ev, BIT_FAIL);
        s_ip = 0;
        if (s_state == 3) s_state = 2;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *g = data;
        s_ip = g->ip_info.ip.addr;
        ESP_LOGI(TAG, "address " IPSTR, IP2STR(&g->ip_info.ip));
        xEventGroupSetBits(s_ev, BIT_IP);
        if (!esp_sntp_enabled()) {           /* the time, once (it asks again hourly) */
            esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
            esp_sntp_setservername(0, "pool.ntp.org");
            esp_sntp_init();
            ESP_LOGI(TAG, "asking pool.ntp.org for the time");
        }
    }
}

void neos_mem_log(const char *where);
static int radio_start(void)
{
    if (s_up) return 1;
    neos_mem_log("before the radio");
    esp_err_t e = nvs_flash_init();          /* the radio keeps its calibration there */
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        e = nvs_flash_init();
    }
    if (e != ESP_OK) { ESP_LOGE(TAG, "nvs: %s", esp_err_to_name(e)); return -1; }
    if (esp_netif_init() != ESP_OK) return -2;
    e = esp_event_loop_create_default();
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) return -3;
    esp_netif_create_default_wifi_sta();
    s_ev = xEventGroupCreate();
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    if ((e = esp_wifi_init(&init)) != ESP_OK) { ESP_LOGE(TAG, "init: %s", esp_err_to_name(e)); return -4; }
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
    esp_wifi_set_storage(WIFI_STORAGE_RAM);  /* wifisave.nb keeps networks, not the chip */
    if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK) return -5;
    if ((e = esp_wifi_start()) != ESP_OK) { ESP_LOGE(TAG, "start: %s", esp_err_to_name(e)); return -6; }
    s_up = 1;
    ESP_LOGI(TAG, "the radio is on");
    neos_mem_log("the radio on (its buffers taken)");
    return 1;
}

static int radio_scan(void)
{
    static wifi_ap_record_t rec[NET_MAX];
    uint16_t n = NET_MAX;
    if (esp_wifi_scan_start(NULL, true) != ESP_OK) return -3;
    if (esp_wifi_scan_get_ap_records(&n, rec) != ESP_OK) return -3;
    s_nnet = 0;
    for (int i = 0; i < n && s_nnet < NET_MAX; i++) {
        net_t *t = &s_net[s_nnet++];
        memcpy(t->name, rec[i].ssid, 32);
        t->name[32] = 0;
        t->rssi = rec[i].rssi;
        t->chan = rec[i].primary;
    }
    ESP_LOGI(TAG, "%d networks", s_nnet);
    return s_nnet;
}

static int radio_join(const char *ssid, const char *pass)
{
    wifi_config_t cfg = {0};
    strlcpy((char *)cfg.sta.ssid, ssid, sizeof cfg.sta.ssid);
    /* 64 hex digits are the key itself (ESP-IDF takes them so): a saved
     * network, wifi.nb keeps the key, not the password */
    if (strlen(pass) == 64) memcpy(cfg.sta.password, pass, 64);
    else strlcpy((char *)cfg.sta.password, pass, sizeof cfg.sta.password);
    cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    cfg.sta.pmf_cfg.capable = true;
    esp_wifi_disconnect();
    xEventGroupClearBits(s_ev, BIT_LINK | BIT_IP | BIT_FAIL);
    s_ip = 0;
    if (esp_wifi_set_config(WIFI_IF_STA, &cfg) != ESP_OK) return -2;
    if (esp_wifi_connect() != ESP_OK) return 0;
    EventBits_t b = xEventGroupWaitBits(s_ev, BIT_LINK | BIT_FAIL, pdFALSE, pdFALSE, pdMS_TO_TICKS(WAIT_MS));
    if (!(b & BIT_LINK)) { esp_wifi_disconnect(); return 0; }
    ESP_LOGI(TAG, "linked to %s", ssid);       /* the password is not logged */
    return 1;
}

static int64_t time_now(void)
{
    time_t t = time(NULL);
    return t > TIME_KNOWN ? (int64_t)t : 0;
}

static int radio_ip_wait(void)
{
    EventBits_t b = xEventGroupWaitBits(s_ev, BIT_IP | BIT_FAIL, pdFALSE, pdFALSE, pdMS_TO_TICKS(WAIT_MS));
    return (b & BIT_IP) != 0;
}
#endif

/* port_tls.c asks before it connects */
int port_wifi_has_ip(void)
{
    return s_state == 3 && s_ip != 0;
}

static int f_probe(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u; (void)a; (void)n;
    if (s_state < 1) s_state = 1;
    return ret(r, 17221);
}

static int f_start(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u; (void)a; (void)n;
    int v = radio_start();
    if (v == 1 && s_state < 2) s_state = 2;
    return ret(r, v);
}

static int f_scan(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u; (void)a; (void)n;
    if (s_state < 2) return ret(r, -1);
    int v = radio_scan();
    if (v > 0) sort_nets();
    return ret(r, v);
}

static int f_join(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    char ssid[40], pass[72];
    if (n != 2) return ret(r, -2);
    if (s_state < 2) return ret(r, -1);
    int ls = arg_str(a[0].v.i32, ssid, sizeof ssid), lp = arg_str(a[1].v.i32, pass, sizeof pass);
    if (ls < 1 || ls > 32 || lp < 8 || lp > 64) return ret(r, -2);   /* 64: the key in hex */
    int v = radio_join(ssid, pass);
    memset(pass, 0, sizeof pass);
    s_state = v == 1 ? 3 : 2;
    return ret(r, v);
}

static int f_state(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u; (void)a; (void)n;
    return ret(r, s_state);
}

static int f_count(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u; (void)a; (void)n;
    return ret(r, s_nnet);
}

static int f_name(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    if (n != 3) return ret(r, -1);
    int i = a[0].v.i32, max = a[2].v.i32;
    if (i < 0 || i >= s_nnet || max < 1) return ret(r, -1);
    int len = (int)strlen(s_net[i].name);
    if (len > max - 1) len = max - 1;
    char buf[34];
    memcpy(buf, s_net[i].name, len);
    buf[len] = 0;
    if (put_out(a[1].v.i32, buf, len + 1)) return ret(r, -1);
    return ret(r, len);
}

static int f_rssi(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    int i = n == 1 ? a[0].v.i32 : -1;
    return ret(r, i >= 0 && i < s_nnet ? s_net[i].rssi : 0);
}

static int f_chan(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    int i = n == 1 ? a[0].v.i32 : -1;
    return ret(r, i >= 0 && i < s_nnet ? s_net[i].chan : 0);
}

static int f_ip_start(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u; (void)a; (void)n;
    if (s_state != 3) return ret(r, 0);
    return ret(r, radio_ip_wait());
}

static int f_ip_state(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u; (void)a; (void)n;
    return ret(r, port_wifi_has_ip());
}

static int f_ip_pump(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    int ms = n == 1 ? a[0].v.i32 : 0;
    if (ms > 1000) ms = 1000;
    if (ms > 0) vTaskDelay(pdMS_TO_TICKS(ms) ? pdMS_TO_TICKS(ms) : 1);
    return ret(r, port_wifi_has_ip());
}

static int f_ip_text(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    if (n != 2 || s_state != 3 || !s_ip) return ret(r, 0);
    char t[16];
    int len = snprintf(t, sizeof t, "%u.%u.%u.%u", (unsigned)(s_ip & 255), (unsigned)(s_ip >> 8 & 255),
                       (unsigned)(s_ip >> 16 & 255), (unsigned)(s_ip >> 24));
    if (len > a[1].v.i32) len = a[1].v.i32;
    if (len < 0 || put_out(a[0].v.i32, t, len)) return ret(r, 0);
    return ret(r, len);
}

static int f_time_unix(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u; (void)a; (void)n;
    return ret(r, (int32_t)time_now());
}

static int f_time_ok(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u; (void)a; (void)n;
    return ret(r, time_now() != 0);
}

/* host_pbkdf2(pass, plen, ssid, slen, out) -> 32: a WPA2 key (PBKDF2-
 * HMAC-SHA1, 4096 rounds) in C. crypto.nb's crypto_pmk uses it where it
 * is given: under the interpreter the same work took about 80 s (QEMU),
 * here well under a second on the chip. */
static int f_pbkdf2(void *u, const wasm_val *a, int n, wasm_val *r)
{
    (void)u;
    uint8_t pass[64], ssid[32], pmk[32];
    size_t got = 0;
    if (n != 5 || !g_rt) return ret(r, -1);
    int pl = a[1].v.i32, sl = a[3].v.i32;
    if (pl < 1 || pl > 64 || sl < 1 || sl > 32) return ret(r, -1);
    if (nb_runtime_mem_read(g_rt, (uint32_t)a[0].v.i32, pass, (size_t)pl, &got) != 0 || got != (size_t)pl) return ret(r, -1);
    if (nb_runtime_mem_read(g_rt, (uint32_t)a[2].v.i32, ssid, (size_t)sl, &got) != 0 || got != (size_t)sl) return ret(r, -1);
    int e = mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA1, pass, (size_t)pl, ssid, (size_t)sl, 4096, 32, pmk);
    memset(pass, 0, sizeof pass);
    if (e != 0 || nb_runtime_mem_write(g_rt, (uint32_t)a[4].v.i32, pmk, 32) != 0) return ret(r, -1);
    memset(pmk, 0, sizeof pmk);
    return ret(r, 32);
}

void port_wifi_register(kernel_t *k)
{
    static const wasm_type p[5] = { WT_I32, WT_I32, WT_I32, WT_I32, WT_I32 };
    static const struct { const char *name; int np; native_fn fn; } f[] = {
        { "wl_probe", 0, f_probe }, { "wl_start", 0, f_start }, { "wl_scan", 0, f_scan },
        { "wl_join", 2, f_join }, { "wl_state", 0, f_state }, { "wl_net_count", 0, f_count },
        { "wl_net_name", 3, f_name }, { "wl_net_rssi", 1, f_rssi }, { "wl_net_chan", 1, f_chan },
        { "ip_start", 0, f_ip_start }, { "ip_state", 0, f_ip_state }, { "ip_text", 2, f_ip_text },
        { "ip_pump", 1, f_ip_pump },
        { "host_time_unix", 0, f_time_unix }, { "host_time_ok", 0, f_time_ok },
        { "host_pbkdf2", 5, f_pbkdf2 },
    };
    if (kernel_register_module(k, "espwifi", MODULE_DRIVER_INPROC, NULL) != K_OK) goto fail;
    for (size_t i = 0; i < sizeof f / sizeof f[0]; i++)
        if (kernel_register_function(k, "espwifi", f[i].name, p, f[i].np, WT_I32, f[i].fn, 0, NULL) != K_OK)
            goto fail;
    if (kernel_mark_ready(k, "espwifi") == K_OK) return;
fail:
    ESP_LOGE(TAG, "espwifi: not registered (the wifi window will find no chip)");
}
