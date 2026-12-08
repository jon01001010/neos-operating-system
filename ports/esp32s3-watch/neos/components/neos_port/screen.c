/* The screen: the shell's canvas (RGBA8) to the panel, only the part
 * that changed (as init/kernel_main.c's present() does on the Pi).
 *   watch: CO5300 AMOLED 410x502 through the Waveshare board package,
 *          RGB565 big-endian, areas on even pixels (the panel's rule).
 *   QEMU:  Espressif's virtual panel, 32 bits a pixel; its window must
 *          be a multiple of 16 wide (416), and it reads only internal
 *          RAM, so rows go through an internal buffer. */
#include <string.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_ops.h"
#include "neos_port.h"

static const char *TAG = "screen";
static esp_lcd_panel_handle_t s_panel;
static uint8_t *s_buf;            /* internal, DMA-able */
static int s_rows;                /* rows per transfer */

#define W 410
#define H 502

#if CONFIG_NEOS_WATCH_QEMU
#include "esp_lcd_qemu_rgb.h"

int neos_port_screen_init(int *w, int *h)
{
    const esp_lcd_rgb_qemu_config_t cfg = { .width = 416, .height = H, .bpp = RGB_QEMU_BPP_32 };
    if (esp_lcd_new_rgb_qemu(&cfg, &s_panel) != ESP_OK) return -1;
    s_rows = 16;
    s_buf = heap_caps_malloc(W * 4 * s_rows, MALLOC_CAP_INTERNAL);
    if (!s_buf) return -1;
    *w = W; *h = H;
    ESP_LOGI(TAG, "QEMU panel %dx%d (window 416 wide)", W, H);
    return 0;
}

/* QEMU's panel has no brightness: off is drawn black (to see it in a
 * screenshot), a dimmed level only logged */
void neos_port_screen_level(int pct)
{
    ESP_LOGI(TAG, "[power] screen %s%d%%", pct ? "" : "off ", pct);
    if (pct || !s_panel) return;
    memset(s_buf, 0, W * 4 * s_rows);
    for (int y = 0; y < H; y += s_rows)
        esp_lcd_panel_draw_bitmap(s_panel, 0, y, W, y + s_rows > H ? H : y + s_rows, s_buf);
}

void neos_port_screen_put(int x0, int y0, int x1, int y1, const uint8_t *rgba, int stride_px)
{
    if (!s_panel || x1 <= x0 || y1 <= y0) return;
    int n = x1 - x0;
    for (int y = y0; y < y1; y += s_rows) {
        int rows = y1 - y < s_rows ? y1 - y : s_rows;
        for (int r = 0; r < rows; r++) {
            const uint8_t *s = rgba + ((size_t)(y + r) * stride_px + x0) * 4;
            uint8_t *d = s_buf + (size_t)r * n * 4;
            for (int i = 0; i < n; i++, s += 4, d += 4) {   /* RGBA -> B G R X */
                d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = 0xFF;
            }
        }
        esp_lcd_panel_draw_bitmap(s_panel, x0, y, x1, y + rows, s_buf);
    }
}

#else   /* the watch */
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_lcd_panel_io.h"
#include "bsp/esp32_s3_touch_amoled_2_06.h"

/* Two buffers: one is converted while the other goes to the panel
 * (the SPI driver queues up to 10 transfers), so converting and sending
 * overlap. s_free counts the buffers not being sent. */
static SemaphoreHandle_t s_free;
static uint8_t *s_bufs[2];
static int s_next;

static bool sent(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *e, void *ctx)
{
    BaseType_t woke = pdFALSE;
    xSemaphoreGiveFromISR(s_free, &woke);
    return woke == pdTRUE;
}

int neos_port_screen_init(int *w, int *h)
{
    esp_lcd_panel_io_handle_t io = NULL;
    s_rows = 32;
    const bsp_display_config_t cfg = { .max_transfer_sz = W * 2 * s_rows };
    if (bsp_display_new(&cfg, &s_panel, &io) != ESP_OK) return -1;
    s_free = xSemaphoreCreateCounting(2, 2);
    const esp_lcd_panel_io_callbacks_t cbs = { .on_color_trans_done = sent };
    esp_lcd_panel_io_register_event_callbacks(io, &cbs, NULL);
    for (int i = 0; i < 2; i++)
        s_bufs[i] = heap_caps_malloc(W * 2 * s_rows, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    s_buf = s_bufs[0];
    if (!s_bufs[0] || !s_bufs[1] || !s_free) return -1;
    bsp_display_brightness_set(80);
    *w = W; *h = H;
    ESP_LOGI(TAG, "CO5300 %dx%d", W, H);
    return 0;
}

/* the brightness in percent; 0 turns the panel off (an AMOLED then
 * draws no current for its pixels) and the next level turns it on */
void neos_port_screen_level(int pct)
{
    static int off;
    if (!s_panel) return;
    if (pct <= 0) {
        bsp_display_brightness_set(0);
        esp_lcd_panel_disp_on_off(s_panel, false);
        off = 1;
        return;
    }
    if (off) { esp_lcd_panel_disp_on_off(s_panel, true); off = 0; }
    bsp_display_brightness_set(pct > 100 ? 100 : pct);
}

void neos_port_screen_put(int x0, int y0, int x1, int y1, const uint8_t *rgba, int stride_px)
{
    if (!s_panel) return;
    /* the panel's rule: start on an even pixel, even width and height */
    x0 &= ~1; y0 &= ~1; x1 = (x1 + 1) & ~1; y1 = (y1 + 1) & ~1;
    if (x1 > W) x1 = W;
    if (y1 > H) y1 = H;
    if (x1 <= x0 || y1 <= y0) return;
    int n = x1 - x0;                  /* even: two pixels a word */
    for (int y = y0; y < y1; y += s_rows) {
        int rows = y1 - y < s_rows ? y1 - y : s_rows;
        xSemaphoreTake(s_free, pdMS_TO_TICKS(200));          /* a buffer not being sent */
        uint8_t *buf = s_bufs[s_next];
        s_next ^= 1;
        for (int r = 0; r < rows; r++) {
            /* RGBA (R first in memory) -> RGB565 big-endian, a pixel a step */
            const uint32_t *s = (const uint32_t *)(rgba + ((size_t)(y + r) * stride_px + x0) * 4);
            uint32_t *d = (uint32_t *)(buf + (size_t)r * n * 2);
            for (int i = 0; i < n; i += 2) {
                uint32_t a = s[i], b = s[i + 1];
                uint32_t va = ((a << 8) & 0xF800) | ((a >> 5) & 0x07E0) | ((a >> 19) & 0x1F);
                uint32_t vb = ((b << 8) & 0xF800) | ((b >> 5) & 0x07E0) | ((b >> 19) & 0x1F);
                *d++ = __builtin_bswap16((uint16_t)va) | ((uint32_t)__builtin_bswap16((uint16_t)vb) << 16);
            }
        }
        esp_lcd_panel_draw_bitmap(s_panel, x0, y, x1, y + rows, buf);
    }
}
#endif
