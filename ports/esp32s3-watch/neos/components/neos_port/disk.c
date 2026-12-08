/* The neosfs partition as a block device for fs/fat.c (pi_block_dev),
 * as the Pi gives it its SD card. Reads are direct. Flash is written in
 * erased 4 KB sectors, so a write of 512-byte blocks reads the sector,
 * changes it, erases and writes it back. */
#include <string.h>
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_heap_caps.h"
#include "pi_block.h"
#include "neos_port.h"

static const char *TAG = "disk";
static const esp_partition_t *s_part;
static uint8_t *s_sec;                 /* one 4 KB flash sector */
#define FSEC 4096

static int d_read(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    return esp_partition_read(s_part, (size_t)lba * 512, buf, (size_t)count * 512) == ESP_OK ? 0 : -1;
}

static int d_write(void *ctx, uint64_t lba, uint32_t count, const void *buf)
{
    const uint8_t *src = buf;
    size_t off = (size_t)lba * 512, left = (size_t)count * 512;
    while (left) {
        size_t sec = off & ~(size_t)(FSEC - 1), in = off - sec;
        size_t n = FSEC - in < left ? FSEC - in : left;
        if (esp_partition_read(s_part, sec, s_sec, FSEC) != ESP_OK) return -1;
        memcpy(s_sec + in, src, n);
        if (esp_partition_erase_range(s_part, sec, FSEC) != ESP_OK) return -1;
        if (esp_partition_write(s_part, sec, s_sec, FSEC) != ESP_OK) return -1;
        off += n; src += n; left -= n;
    }
    return 0;
}

int neos_port_disk(pi_block_dev *out)
{
    s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_FAT, "neosfs");
    if (!s_part) { ESP_LOGE(TAG, "no neosfs partition"); return -1; }
    s_sec = heap_caps_malloc(FSEC, MALLOC_CAP_INTERNAL);
    if (!s_sec) return -1;
    memset(out, 0, sizeof *out);
    out->read = d_read;
    out->write = d_write;
    out->total_blocks = s_part->size / 512;
    ESP_LOGI(TAG, "neosfs: %u KB of flash", (unsigned)(s_part->size / 1024));
    return 0;
}
