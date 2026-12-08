/* The TF (microSD) card as a block device for fs/fat.c (pi_block_dev),
 * as the Pi gives it its SD card: raw sectors through ESP-IDF's SDMMC
 * host driver; NEos's own fs/fat.c does the FAT (and finds the first
 * FAT partition in the card's MBR itself).
 * Pins and bus width are the board package's (BSP_SD_CLK/CMD/D0, 1 bit,
 * as its bsp_sdcard_mount sets the slot up; only the VFS mount is not
 * used). The driver's DMA needs internal memory: a buffer not in it
 * (PSRAM is the default malloc here) goes through a 4 KB bounce buffer.
 * QEMU: its SDMMC takes an image (tools/neosq.sh: SD=card.img); without
 * one, no card, as on a watch with the slot empty.
 * Getting a card going (2026-12-02: the watch did not take its card and
 * said nothing): the ESP32-S3's weak internal pull-ups on CMD and D0 too
 * (Espressif's SD pull-up requirements page: 10k external ones are
 * needed, the internal ones help; Waveshare's schematic shows two 10k
 * by the slot, on CS/D3 and CMD as its text reads, none on D0; the BSP
 * turns no internal ones on); then up to four tries, each
 * from a fresh host: 20 MHz, 20 MHz again after 250 ms (a card still
 * powering up), 5 MHz, 400 kHz; a try counts only if sector 0 can be
 * read too. The board has no power switch for the slot (its AXP2101
 * rails are left as Waveshare's own examples leave them; the slot is on
 * the 3.3 V line). What happened is kept in words for the screen
 * (neos_port_sdcard_info). */
#include <string.h>
#include <stdio.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "neos_port.h"

#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"
#if CONFIG_NEOS_WATCH_QEMU
#define BSP_SD_CLK GPIO_NUM_2      /* no board package in QEMU: the board's */
#define BSP_SD_CMD GPIO_NUM_1      /* pins (QEMU's SDMMC does not use them) */
#define BSP_SD_D0  GPIO_NUM_3
#else
#include "bsp/esp32_s3_touch_amoled_2_06.h"
#endif

static const char *TAG = "sdcard";

#define BOUNCE 8                       /* sectors in the bounce buffer */
static sdmmc_host_t s_host = SDMMC_HOST_DEFAULT();
static sdmmc_card_t s_card;
static uint8_t *s_buf;
static int s_on;
static char s_info[96] = "not looked for";

const char* neos_port_sdcard_info(void) { return s_info; }

static int direct(const void *p)
{
    return esp_ptr_dma_capable(p) && ((uintptr_t)p & 3) == 0;
}

static int s_read(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    if (direct(buf))
        return sdmmc_read_sectors(&s_card, buf, (size_t)lba, count) == ESP_OK ? 0 : -1;
    uint8_t *dst = buf;
    while (count) {
        uint32_t n = count < BOUNCE ? count : BOUNCE;
        if (sdmmc_read_sectors(&s_card, s_buf, (size_t)lba, n) != ESP_OK) return -1;
        memcpy(dst, s_buf, n * 512);
        dst += n * 512; lba += n; count -= n;
    }
    return 0;
}

static int s_write(void *ctx, uint64_t lba, uint32_t count, const void *buf)
{
    if (direct(buf))
        return sdmmc_write_sectors(&s_card, buf, (size_t)lba, count) == ESP_OK ? 0 : -1;
    const uint8_t *src = buf;
    while (count) {
        uint32_t n = count < BOUNCE ? count : BOUNCE;
        memcpy(s_buf, src, n * 512);
        if (sdmmc_write_sectors(&s_card, s_buf, (size_t)lba, n) != ESP_OK) return -1;
        src += n * 512; lba += n; count -= n;
    }
    return 0;
}

int neos_port_sdcard(pi_block_dev *out)
{
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.clk = BSP_SD_CLK;
    slot.cmd = BSP_SD_CMD;
    slot.d0 = BSP_SD_D0;
    slot.d1 = slot.d2 = slot.d3 = GPIO_NUM_NC;
    slot.d4 = slot.d5 = slot.d6 = slot.d7 = GPIO_NUM_NC;
    slot.cd = SDMMC_SLOT_NO_CD;
    slot.wp = SDMMC_SLOT_NO_WP;
    slot.width = 1;
    slot.flags = SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    if (!s_buf) s_buf = heap_caps_malloc(BOUNCE * 512, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!s_buf) { snprintf(s_info, sizeof s_info, "no memory for its buffer"); return -1; }
    static const struct { int khz, wait_ms; } tries[] = {
        { SDMMC_FREQ_DEFAULT, 0 }, { SDMMC_FREQ_DEFAULT, 250 }, { 5000, 50 }, { SDMMC_FREQ_PROBING, 50 },
    };
    esp_err_t e = ESP_FAIL;
    const char* stage = "";
    int t;
    for (t = 0; t < (int)(sizeof tries / sizeof tries[0]); t++) {
        if (tries[t].wait_ms) vTaskDelay(pdMS_TO_TICKS(tries[t].wait_ms));
        s_host.max_freq_khz = tries[t].khz;
        stage = "the SD host would not start";
        if ((e = s_host.init()) != ESP_OK) break;
        stage = "the slot's pins would not set";
        e = sdmmc_host_init_slot(s_host.slot, &slot);
        if (e == ESP_OK) {
            stage = "no card answered";
            esp_log_level_set("sdmmc_common", ESP_LOG_NONE);   /* no card: no error lines */
            esp_log_level_set("sdmmc_sd", ESP_LOG_NONE);
            e = sdmmc_card_init(&s_host, &s_card);
            esp_log_level_set("sdmmc_common", ESP_LOG_INFO);
            esp_log_level_set("sdmmc_sd", ESP_LOG_INFO);
        }
        if (e == ESP_OK) {
            stage = "the card answered but its first sector could not be read";
            e = sdmmc_read_sectors(&s_card, s_buf, 0, 1);
        }
        if (e == ESP_OK) break;
        s_host.deinit();
        /* no answer at all twice: an empty slot, not a slow card (the
         * card is always first asked at 400 kHz: a lower clock only helps
         * a card that answered and then failed) */
        if (t == 1 && !strcmp(stage, "no card answered")) { t++; break; }
    }
    if (e != ESP_OK) {
        snprintf(s_info, sizeof s_info, "%s (%s)", stage, esp_err_to_name(e));
        ESP_LOGI(TAG, "no TF card: %s", s_info);
        heap_caps_free(s_buf); s_buf = NULL;
        return -1;
    }
    s_on = 1;
    memset(out, 0, sizeof *out);
    out->read = s_read;
    out->write = s_write;
    out->total_blocks = (uint64_t)s_card.csd.capacity * s_card.csd.sector_size / 512;
    snprintf(s_info, sizeof s_info, "%s, %u MB, %u kHz%s", s_card.cid.name,
             (unsigned)(out->total_blocks / 2048), (unsigned)s_card.real_freq_khz,
             t ? " (not at the first try)" : "");
    ESP_LOGI(TAG, "TF card %s, 1 bit, try %d", s_info, t + 1);
    return 0;
}

/* A card in but not used (no FAT, no MODULES): let the host go. */
void neos_port_sdcard_off(void)
{
    if (!s_on) return;
    s_host.deinit();
    heap_caps_free(s_buf); s_buf = NULL;
    s_on = 0;
}
