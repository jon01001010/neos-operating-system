/* Input: touch as NEos's pointer, marked a touch (host_pointer(4) = 2:
 * the pointer module then gives no cursor). A press, a move while
 * pressed and a release become pointer events, as the Pi's mouse does
 * (init/kernel_main.c pointer_set).
 *   watch: the touch chip through the board package; its interrupt
 *          line wakes the wait (nothing polled while untouched), then
 *          it is read at each report the chip signals (at most 10 ms
 *          apart) while a finger is down.
 *   QEMU:  no touch: lines on the serial port, "d X Y" down, "m X Y"
 *          move, "u" up. */
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "neos_port.h"

extern int  host_pointer_state[5];
extern void host_pointer_push(int type, int x, int y);
extern int  host_pointer_pending(void);
void shell_note_input(void);

static int s_down, s_moved, s_mute;

/* muted (the screen is off): a touch only wakes, it is no tap */
void neos_port_input_mute(int on) { s_mute = on; }

/* one touch sample: x, y, and whether a finger is down */
static void touch_at(int x, int y, int down)
{
    int *st = host_pointer_state;
    if (s_mute) {
        if (down != s_down) s_moved = 1;
        s_down = down;
        return;
    }
    st[3] = 1;                       /* a pointer is there */
    st[4] = 2;                       /* and it is a touch */
    if (down) {
        if (x != st[0] || y != st[1]) { if (s_down) s_moved = 1; }
        st[0] = x; st[1] = y;
    }
    if (down && !s_down) { st[2] = 1; host_pointer_push(1, st[0], st[1]); shell_note_input(); }
    else if (!down && s_down) { st[2] = 0; host_pointer_push(2, st[0], st[1]); shell_note_input(); }
    else if (down && s_moved) shell_note_input();
    s_down = down;
}

int neos_port_touch_down(void) { return s_down; }

int neos_port_input_took(void)
{
    int m = s_moved || host_pointer_pending();
    s_moved = 0;
    return m;
}

#if CONFIG_NEOS_WATCH_QEMU
void neos_port_input_init(void) { ESP_LOGI("input", "QEMU: touches as serial lines d X Y / m X Y / u"); }

static char s_line[32];
static int s_len;

static void poll(void)
{
    int c;
    while ((c = getchar()) != EOF) {
        if (c == '\r' || c == '\n') {
            s_line[s_len] = 0;
            int x = 0, y = 0;
            if (s_line[0] == 'd' && sscanf(s_line + 1, "%d %d", &x, &y) == 2) touch_at(x, y, 1);
            else if (s_line[0] == 'm' && sscanf(s_line + 1, "%d %d", &x, &y) == 2) touch_at(x, y, 1);
            else if (s_line[0] == 'u') touch_at(0, 0, 0);
            s_len = 0;
        } else if (s_len < (int)sizeof s_line - 1) s_line[s_len++] = (char)c;
    }
}

void neos_port_input_wait(int ms)
{
    /* QEMU only: the serial port is looked at every 20 ms */
    poll();
    if (ms > 20) ms = 20;
    vTaskDelay(pdMS_TO_TICKS(ms > 0 ? ms : 1));
    poll();
}

#else   /* the watch */
#include "esp_lcd_touch.h"
#include "bsp/esp32_s3_touch_amoled_2_06.h"
#include "bsp/touch.h"

static esp_lcd_touch_handle_t s_tp;
static SemaphoreHandle_t s_irq;
static int s_irq_ok;                 /* 0: no interrupt line, read every 20 ms */

static void touch_irq(esp_lcd_touch_handle_t tp)
{
    BaseType_t woke = pdFALSE;
    xSemaphoreGiveFromISR(s_irq, &woke);
    if (woke) portYIELD_FROM_ISR();
}

void neos_port_input_init(void)
{
    s_irq = xSemaphoreCreateBinary();
    if (bsp_touch_new(NULL, &s_tp) != ESP_OK || !s_tp) { ESP_LOGE("input", "no touch"); return; }
    s_irq_ok = esp_lcd_touch_register_interrupt_callback(s_tp, touch_irq) == ESP_OK;
    if (!s_irq_ok) ESP_LOGW("input", "touch interrupt not set: read every 20 ms instead");
    ESP_LOGI("input", "touch ready");
}

static void poll(void)
{
    if (!s_tp || esp_lcd_touch_read_data(s_tp) != ESP_OK) return;
    esp_lcd_touch_point_data_t p[1];
    uint8_t n = 0;
    esp_lcd_touch_get_data(s_tp, p, &n, 1);
    if (n > 0) touch_at(p[0].x, p[0].y, 1);
    else if (s_down) touch_at(0, 0, 0);
}

void neos_port_input_wait(int ms)
{
    if (ms <= 0) ms = 1;
    if (!s_irq_ok) {                 /* no interrupt line: read every 20 ms */
        vTaskDelay(pdMS_TO_TICKS(ms < 20 ? ms : 20));
        poll();
        return;
    }
    if (s_down) {
        /* a finger is down: read it as soon as the chip has a new point
         * (it signals each report, about every 10 ms), at most 10 ms
         * later, so a frame is drawn from where the finger is now, not
         * from where it was a fixed sleep ago */
        if (ms > 1) xSemaphoreTake(s_irq, pdMS_TO_TICKS(ms < 10 ? ms : 10));
        poll();
        return;
    }
    /* untouched: sleep until the touch chip's interrupt or the time */
    if (xSemaphoreTake(s_irq, pdMS_TO_TICKS(ms)) == pdTRUE) poll();
}
#endif
