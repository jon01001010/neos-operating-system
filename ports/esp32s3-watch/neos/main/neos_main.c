/* NEos on the watch: boot and the main loop, as init/kernel_main.c does
 * on the Pi, the watch's way.
 *   - the screen (the port), the kernel and host services (the shell)
 *   - what only the watch has, as host functions of its own module
 *     "host_port" (registered here, not in the kernel): host_battery,
 *     host_mem_stat, host_restart_note (port_crash.c);
 *     and "espwifi" (port_wifi.c): the wl_* and ip_* wifi.nb calls;
 *     "espnet" (port_net.c): a TCP listener for the receive window
 *   - the modules: the card is the TF card when one is in with a FAT
 *     volume and a MODULES folder, else the neosfs flash partition;
 *     shell_use_card loads its MODULES folder and modules save their
 *     footers into it
 *   - the session: the module that provides desktop_pump (the desktop;
 *     on a screen this narrow its compact layout: the swipe home)
 *   - the loop: pump, the changed part of the canvas to the panel,
 *     changed footers saved once input has been quiet, the on-change
 *     checks, then sleep until a touch or the time the pump asked for.
 * Steps 1 and 2 (kernel and drawing checks) passed in QEMU and on the
 * watch; their code is in git history (a0d6155, 721e433). */
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "shell_host.h"
#include "host_draw.h"
#include "fat.h"
#include "neos_port.h"

static const char *TAG = "neos";

#define SESSION_PUMP  "desktop_pump"
#define SAVE_QUIET_MS 1500                   /* as on the Pi */

extern int host_screen_info[10];
extern int host_pointer_state[5];

static int32_t now_ms(void) { return (int32_t)(esp_timer_get_time() / 1000); }
static void sleep_ms(int ms) { vTaskDelay(pdMS_TO_TICKS(ms) ? pdMS_TO_TICKS(ms) : 1); }

static void present(shell_t *sh)
{
    int x0, y0, x1, y1;
    if (!host_draw_take_dirty("host_draw", &x0, &y0, &x1, &y1)) return;
    neos_port_screen_put(x0, y0, x1, y1, shell_framebuffer(sh), shell_framebuffer_width(sh));
}

/* host_battery(which) -> i32: the power chip, read when asked (the
 * battery module's battery_status passes it on). which 0 percent or -1
 * no battery, 1 charging 0/1, 2 USB power 0/1, 3 battery mV; -1 when
 * the chip did not answer (QEMU: always). */
static int port_battery(void *user, const wasm_val *args, int n_args, wasm_val *result)
{
    (void)user;
    int32_t v = n_args == 1 ? neos_port_battery(args[0].v.i32) : -1;
    if (result) { result->t = WT_I32; result->v.i32 = v; }
    return K_OK;
}

/* host_mem_stat(which) -> i32, in KB: 0 free internal RAM, 1 free
 * PSRAM, 2 the largest free PSRAM block, 3 the largest free internal
 * block, 4 the least PSRAM free since boot. A module's memory is one
 * block (it grows by realloc), so a module asking N pages needs a free
 * block of N x 64 KB, not only that much free in all (sysinfo's "mem"
 * row; the Pi has no such function). */
static int port_mem_stat(void *user, const wasm_val *args, int n_args, wasm_val *result)
{
    (void)user;
    int32_t v = -1;
    switch (n_args == 1 ? args[0].v.i32 : -1) {
    case 0: v = (int32_t)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024); break;
    case 1: v = (int32_t)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024); break;
    case 2: v = (int32_t)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024); break;
    case 3: v = (int32_t)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024); break;
    case 4: v = (int32_t)(heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM) / 1024); break;
    }
    if (result) { result->t = WT_I32; result->v.i32 = v; }
    return K_OK;
}

/* the shell asks before it loads a module file (shell_host.h) */
int shell_mem_room_kb(int which)
{
    return (int)((which ? heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)
                        : heap_caps_get_free_size(MALLOC_CAP_SPIRAM)) / 1024);
}

/* the memory on the serial log: free internal, free PSRAM and its
 * largest block (a module's pages need one block) */
void neos_mem_log(const char *where)
{
    ESP_LOGI(TAG, "[mem] %s: free internal %u KB, PSRAM %u KB, largest PSRAM block %u KB",
             where, (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
}

/* The watch's own host functions, in a module of the port's. A module
 * declares "// extern i32 host_battery(i32)" and the shell binds the
 * call to whichever module provides it, on its first call. */
void port_wifi_register(kernel_t *k);
void port_net_register(kernel_t *k);
void port_tls_register(kernel_t *k);
void port_crash_boot(void);
int port_crash_register(kernel_t *k);

static void port_register(kernel_t *k)
{
    static const wasm_type p1[1] = { WT_I32 };
    if (kernel_register_module(k, "host_port", MODULE_DRIVER_INPROC, NULL) != K_OK
        || kernel_register_function(k, "host_port", "host_battery", p1, 1, WT_I32,
                                    port_battery, 0, NULL) != K_OK
        || kernel_register_function(k, "host_port", "host_mem_stat", p1, 1, WT_I32,
                                    port_mem_stat, 0, NULL) != K_OK
        || port_crash_register(k) != K_OK
        || kernel_mark_ready(k, "host_port") != K_OK)
        ESP_LOGE(TAG, "host_port: not registered (no battery for modules)");
}

/* the power module's answer (power.nb: it decides, the port does);
 * dflt when there is no power module */
static int power_ask(shell_t *sh, const char *fn, int idle_s, int dflt)
{
    wasm_val a = { .t = WT_I32, .v.i32 = idle_s }, r = {0};
    return shell_call(sh, "power", fn, &a, 1, &r) == K_OK ? r.v.i32 : dflt;
}

/* What a folder holds, for the words on the screen: module files
 * (.NB), other files, folders, and the first few names. */
typedef struct { int nb, other, dirs; char names[64]; } folder_look;

static int look_cb(void *user, const char *name, uint32_t size, int is_dir)
{
    folder_look *f = user;
    size_t n = strlen(name), l = strlen(f->names);
    (void)size;
    if (is_dir) f->dirs++;
    else if (n > 3 && !strcmp(name + n - 3, ".NB")) f->nb++;
    else f->other++;
    if (l + n + 3 < sizeof f->names && (is_dir || n <= 3 || strcmp(name + n - 3, ".NB")))
        snprintf(f->names + l, sizeof f->names - l, "%s%s%s", l ? " " : "", name, is_dir ? "/" : "");
    return 0;
}

/* (a long card name or folder list is cut short on purpose) */
#pragma GCC diagnostic ignored "-Wformat-truncation"

/* The TF card at boot: 1 if it is to be used (a FAT volume with module
 * files in MODULES), and in st what was found, in words for the screen
 * (host_card_status: the SD inspector shows it at the top). *mounted:
 * the card has a FAT volume (it stays reachable as a second volume). */
static int tf_card_look(pi_block_dev *sd, fat_fs *tf, int *mounted, char *st, size_t max)
{
    char why[96];
    *mounted = 0;
    if (neos_port_sdcard(sd) != 0) {
        snprintf(st, max, "TF card: %s. Modules from the flash.", neos_port_sdcard_info());
        return 0;
    }
    if (fat_why(sd, why, sizeof why) != 0 || fat_mount(tf, sd) != 0) {
        snprintf(st, max, "TF card %s: %s. Modules from the flash.", neos_port_sdcard_info(), why);
        return 0;
    }
    *mounted = 1;
    folder_look m = {0};
    if (fat_list_all(tf, "MODULES", look_cb, &m) != 0) {
        folder_look top = {0};
        fat_list_all(tf, "", look_cb, &top);
        snprintf(st, max, "TF card %s, %s: no MODULES folder at its top%s%s%s. Modules from the flash.",
                 neos_port_sdcard_info(), why, top.names[0] ? " (the top has: " : "",
                 top.names, top.names[0] ? ")" : "");
        return 0;
    }
    if (m.nb == 0) {
        snprintf(st, max, "TF card %s, %s: MODULES has no .nb files%s%s%s. Modules from the flash.",
                 neos_port_sdcard_info(), why, m.names[0] ? " (it has: " : "",
                 m.names, m.names[0] ? "; the files must be in MODULES itself)" : "");
        return 0;
    }
    snprintf(st, max, "TF card %s, %s: in use, %d module files in MODULES.",
             neos_port_sdcard_info(), why, m.nb);
    return 1;
}

static unsigned kb(int caps) { return (unsigned)(heap_caps_get_free_size(caps) / 1024); }

void app_main(void)
{
    port_crash_boot();                       /* why the last restart: [restart] */
    ESP_LOGI(TAG, "NEos on the ESP32-S3: free internal %u KB, PSRAM %u KB",
             kb(MALLOC_CAP_INTERNAL), kb(MALLOC_CAP_SPIRAM));

    int w = 0, h = 0;
    if (neos_port_screen_init(&w, &h) != 0) { ESP_LOGE(TAG, "no screen"); return; }
    host_screen_info[0] = host_screen_info[2] = host_screen_info[4] = w;
    host_screen_info[1] = host_screen_info[3] = host_screen_info[5] = h;

    shell_config cfg = {0};
    cfg.canvas_width = w;
    cfg.canvas_height = h;
    cfg.enable_draw = 1; cfg.enable_input = 1;
    cfg.enable_persist = 1; cfg.enable_clipboard = 1;
    cfg.log_sink = 1;
    /* load on demand: a module saying `park: 1` is parked when loaded and
     * built again on its first call; at most 4 such awake at once */
    cfg.park = 1; cfg.park_awake = 4;
    /* the boot screen (bootscreen.nb): drawn by the shell while the
     * modules load, straight to the panel */
    cfg.screen_put = neos_port_screen_put;
    cfg.sleep_ms = sleep_ms;
    neos_mem_log("before the shell");
    shell_t *sh = shell_create(&cfg);
    if (!sh) { ESP_LOGE(TAG, "shell_create failed"); return; }
    neos_mem_log("the shell made");
    kernel_t *k = shell_kernel(sh);
    port_register(k);
    port_wifi_register(k);
    port_net_register(k);
    port_tls_register(k);

    /* The card: the TF card if one is in with a FAT volume holding
     * module files in MODULES, else the neosfs flash volume (two fat_fs:
     * fs/fat.c keeps a FAT sector cached per volume). Both stay mounted
     * when both are there: the one not used is volume 1 for the SD
     * inspector. What was found is said on the screen (the inspector's
     * top line) as well as here. */
    static pi_block_dev sd, disk;
    static fat_fs tf, flash;
    static char st[256];
    int loaded = 0, tf_fat = 0, flash_ok = 0;
    unsigned before = kb(MALLOC_CAP_SPIRAM) + kb(MALLOC_CAP_INTERNAL);
    int on_tf = tf_card_look(&sd, &tf, &tf_fat, st, sizeof st);
    ESP_LOGI(TAG, "[card] %s", st);
    if (neos_port_disk(&disk) == 0 && fat_mount(&flash, &disk) == 0) flash_ok = 1;
    /* the watch's own set (the flash's MODULES) loads first from a card
     * that holds more (the Pi's whole set: its services filled the memory
     * before the watch's taskbar could load) */
    if (on_tf && flash_ok)
        ESP_LOGI(TAG, "[card] the watch's own %d modules first", shell_first_from(sh, &flash));
    if (on_tf) loaded = shell_use_card(sh, &tf);
    else if (!tf_fat) neos_port_sdcard_off();
    if (!on_tf) {
        if (flash_ok) {
            ESP_LOGI(TAG, "[card] flash (neosfs), FAT%d volume", flash.bits);
            loaded = shell_use_card(sh, &flash);
        } else ESP_LOGE(TAG, "no FAT volume in neosfs: no modules");
    }
    if (on_tf) shell_add_volume(sh, &tf, "TF card");
    if (flash_ok) shell_add_volume(sh, &flash, "flash");
    if (!on_tf && tf_fat) shell_add_volume(sh, &tf, "TF card");
    shell_card_status(sh, st);
    ESP_LOGI(TAG, "[modules] %d loaded, %d not (the SD inspector lists why); [mem] they took %u KB (free internal %u KB, PSRAM %u KB)",
             loaded, shell_not_loaded_count(), before - kb(MALLOC_CAP_SPIRAM) - kb(MALLOC_CAP_INTERNAL),
             kb(MALLOC_CAP_INTERNAL), kb(MALLOC_CAP_SPIRAM));
    neos_mem_log("modules loaded");

    char session[64] = "";
    if (kernel_provider(k, SESSION_PUMP, session, sizeof session) != 1) session[0] = 0;
    shell_init_modules(sh);
    neos_port_input_init();
    /* the power chip once, so the console log says what it read; then
     * the same through the battery module, as the bar asks it */
    neos_port_battery_log();
    {
        int32_t b[3];
        for (int i = 0; i < 3; i++) {
            wasm_val a = { .t = WT_I32, .v.i32 = i }, r = {0};
            b[i] = shell_call(sh, "battery", "battery_status", &a, 1, &r) == K_OK ? r.v.i32 : -99;
        }
        ESP_LOGI(TAG, "battery_status: percent %d, charging %d, usb %d%s",
                 (int)b[0], (int)b[1], (int)b[2], b[0] == -99 ? " (no battery module)" : "");
    }
    host_pointer_state[0] = w / 2; host_pointer_state[1] = h / 2;
    host_pointer_state[4] = 2;                /* the watch's pointer is a finger */
    neos_mem_log("ready");
    ESP_LOGI(TAG, "[boot] ready: session %s", session[0] ? session : "(none)");

    int32_t last_input = 0;
    int level = -1;                          /* the screen's brightness now */
    for (;;) {
        /* the screen by how long since the last touch: power_level */
        int idle_s = (now_ms() - last_input) / 1000;
        int want = power_ask(sh, "power_level", idle_s, 80);
        if (want != level) {
            if (want == 0 && shell_cas10_pending(sh)) shell_cas10_flush(sh);
            neos_port_screen_level(want);
            level = want;
        }
        if (level == 0) {
            /* off: nothing is drawn and no window runs until a touch,
             * and that touch only wakes the screen (it is no tap) */
            neos_port_input_mute(1);
            do neos_port_input_wait(60000); while (!neos_port_input_took());
            while (neos_port_touch_down()) neos_port_input_wait(50);
            neos_port_input_took();
            neos_port_input_mute(0);
            last_input = now_ms();
            level = power_ask(sh, "power_level", 0, 80);
            neos_port_screen_put(0, 0, w, h, shell_framebuffer(sh), shell_framebuffer_width(sh));
            neos_port_screen_level(level);
            continue;
        }
        wasm_val r = {0};
        int wait_ms = 1000;
        int32_t t0 = now_ms();
        if (session[0] && shell_call(sh, session, SESSION_PUMP, NULL, 0, &r) == K_OK)
            wait_ms = r.v.i32;
        int32_t t1 = now_ms();
        if (host_draw_take_present("host_draw")) present(sh);
#ifdef NEOS_FRAME_TRACE     /* how long a frame takes while a finger is down */
        if (neos_port_touch_down()) {
            /* and which modules the frame called, how often */
            static uint32_t last_in[256];
            static module_info mi[256];
            int n = 256;
            kernel_t *kk = shell_kernel(sh);
            kernel_list_modules(kk, mi, &n);
            printf("[frame] pump %d ms, present %d ms:", (int)(t1 - t0), (int)(now_ms() - t1));
            for (int i = 0; i < n && i < 256; i++) {
                uint32_t in = (uint32_t)kernel_stat(kk, i, KS_IN);
                if (in != last_in[i] && t1 - t0 > 4) printf(" %s:%u", mi[i].name, (unsigned)(in - last_in[i]));
                last_in[i] = in;
            }
            printf("\n");
            /* what the busiest callers called, by function (this frame) */
            static char tn[512][48]; static uint32_t tc[512]; static int tnn;
            int big = t1 - t0 > 4;
            for (int i = 0; i < n && i < 256; i++) {
                if (strcmp(mi[i].name, "winedit") && strcmp(mi[i].name, "desktop") &&
                    strcmp(mi[i].name, "button") && strcmp(mi[i].name, "frame") &&
                    strcmp(mi[i].name, "scroller") && strcmp(mi[i].name, "taskbar")) continue;
                if (big) printf("[frame]   %s:", mi[i].name);
                for (int j = 0; j < 16; j++) {
                    char nm[32], key[48];
                    int c = kernel_stat_top(kk, i, j, nm, sizeof nm);
                    if (c < 0) break;
                    snprintf(key, sizeof key, "%s/%s", mi[i].name, nm);
                    int e = 0;
                    while (e < tnn && strcmp(tn[e], key)) e++;
                    if (e == tnn && tnn < 512) { strcpy(tn[tnn], key); tc[tnn] = 0; tnn++; }
                    if (e < 512) { if (big && (uint32_t)c != tc[e]) printf(" %s %u", nm, (unsigned)(c - tc[e])); tc[e] = c; }
                }
                if (big) printf("\n");
            }
        }
#else
        (void)t0; (void)t1;
#endif

        /* a changed module is saved into its file once input has been
         * quiet for a moment (as on the Pi) */
        if (shell_cas10_pending(sh)) {
            int32_t quiet = now_ms() - last_input;
            if (quiet >= SAVE_QUIET_MS) shell_cas10_flush(sh);
            else if (wait_ms > SAVE_QUIET_MS - quiet) wait_ms = SAVE_QUIET_MS - quiet;
        }
        shell_change_run(sh);
        int cw = shell_change_wait(sh);
        if (cw >= 0 && wait_ms > cw) wait_ms = cw;
        /* wake for the next dim or off */
        int nx = power_ask(sh, "power_next", idle_s, -1);
        if (nx >= 0 && wait_ms > nx * 1000) wait_ms = nx * 1000;
        if (wait_ms < 0) wait_ms = 0;
        if (wait_ms > 60000) wait_ms = 60000;

        /* sleep until a touch, or the time the pump asked for */
        int32_t deadline = now_ms() + wait_ms;
        for (;;) {
            int left = deadline - now_ms();
            if (left <= 0) break;
            neos_port_input_wait(left);
            if (neos_port_input_took()) { last_input = now_ms(); break; }
        }
    }
}
