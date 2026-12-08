/* NEos on the watch: what the ESP32-S3 gives in place of the Pi.
 * Each function here is one the shell or a host service calls on the
 * Pi; on the watch it does the same job with ESP-IDF, or says plainly
 * that the hardware is not here. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "esp_timer.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nb_native.h"
#include "pi_block.h"

/* host/host_time.c on chips that are not ARM. */
uint64_t neos_port_time_us(void) { return (uint64_t)esp_timer_get_time(); }

/* arch/arm64 */
void arch_restart(void) { esp_restart(); }
void arch_halt(void) { for (;;) vTaskDelay(portMAX_DELAY); }
void arch_watchdog(int seconds) { (void)seconds; }   /* to do: the task watchdog */
void arch_watchdog_feed(void) {}

/* nb/nb_native.c makes ARM code: the watch runs every module in the
 * interpreter (the shell says so and goes on). */
int nb_program_compile_native(nb_program *p, nb_native_info *info)
{
    (void)p;
    if (info) {
        memset(info, 0, sizeof *info);
        snprintf(info->reason, sizeof info->reason, "no native compiler for this chip");
    }
    return -1;
}

/* The Pi's firmware mailbox: no such thing here. */
int mbox_call(volatile uint32_t *buf) { (void)buf; return -1; }

/* The Pi's SD host: the watch's TF card comes later (SDMMC). */
int pi_block_init_sdhost(pi_block_dev *out) { (void)out; return -1; }
void pi_sdhost_clock_info(uint32_t *core_hz, int *fw_divider, uint32_t *sd_hz)
{
    if (core_hz) *core_hz = 0;
    if (fw_divider) *fw_divider = 0;
    if (sd_hz) *sd_hz = 0;
}

/* The Pi's USB: the watch has none in use. */
int pi_usb_describe(int index, char *out, int max)
{
    (void)index;
    if (out && max > 0) snprintf(out, (size_t)max, "no usb on the watch");
    return -1;
}
