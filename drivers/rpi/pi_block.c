// pi_block.c — RAM-backed block device + EMMC stub.

#include <stdio.h>
#include "pi_block.h"
#include <string.h>

/* ─── RAM-disk backend ───────────────────────────────────────────── */

typedef struct {
    uint8_t* mem;
    uint64_t total_blocks;
} ram_ctx;

static int ram_read(void* ctx, uint64_t lba, uint32_t count, void* buf) {
    ram_ctx* r = (ram_ctx*)ctx;
    if (lba + count > r->total_blocks) return -1;
    memcpy(buf, r->mem + lba * PI_BLOCK_SIZE, count * PI_BLOCK_SIZE);
    return 0;
}

static int ram_write(void* ctx, uint64_t lba, uint32_t count, const void* buf) {
    ram_ctx* r = (ram_ctx*)ctx;
    if (lba + count > r->total_blocks) return -1;
    memcpy(r->mem + lba * PI_BLOCK_SIZE, buf, count * PI_BLOCK_SIZE);
    return 0;
}

/* One static ramdisk context. (We only ever instantiate one.) */
static ram_ctx g_ram_ctx;

int pi_block_init_ram(pi_block_dev* out, void* backing, size_t backing_size) {
    if (!out || !backing || backing_size < PI_BLOCK_SIZE) return -1;
    g_ram_ctx.mem = (uint8_t*)backing;
    g_ram_ctx.total_blocks = backing_size / PI_BLOCK_SIZE;
    out->read         = ram_read;
    out->write        = ram_write;
    out->ctx          = &g_ram_ctx;
    out->total_blocks = g_ram_ctx.total_blocks;
    return 0;
}

/* pi_block_init_emmc is implemented in pi_emmc.c (the real BCM2837 driver). */

/* ── The SD card ──────────────────────────────────────────────────── */
#include "pi_mailbox.h"

static int has_boot_sector(pi_block_dev* d) {
    static uint8_t sec[PI_BLOCK_SIZE];
    if (d->read(d->ctx, 0, 1, sec) != 0) return 0;
    return sec[510] == 0x55 && sec[511] == 0xAA;
}

/* 1 if the firmware's command line (cmdline.txt on the card) holds word */
static int cmdline_has(const char* word) {
    static volatile uint32_t __attribute__((aligned(16))) m[72];
    m[0] = sizeof m; m[1] = 0;
    m[2] = 0x00050001;            /* get command line */
    m[3] = 256; m[4] = 0;
    for (int i = 5; i < 71; i++) m[i] = 0;
    m[69] = 0;                    /* end tag after the 256-byte value */
    if (mbox_call(m) != 0 || !(m[4] & 0x80000000u)) return 0;
    char line[257];
    uint32_t n = m[4] & 0x7FFFFFFFu;
    if (n > 256) n = 256;
    for (uint32_t i = 0; i < n; i++) line[i] = ((volatile char*)&m[5])[i];
    line[n] = 0;
    size_t wl = strlen(word);
    for (const char* p = line; (p = strstr(p, word)) != NULL; p += wl)
        if ((p == line || p[-1] == ' ') && (p[wl] == 0 || p[wl] == ' ' || p[wl] == '\n')) return 1;
    return 0;
}

/* What each controller answered at the last pi_block_init_card, in
 * words (the boot screen says it when no card was found). */
char pi_block_why[96];

int pi_block_init_card(pi_block_dev* out, const char** via) {
    /* Ask the firmware to power the SD slot (device 0: on, wait). */
    static volatile uint32_t __attribute__((aligned(16))) m[8];
    m[0] = 8 * 4; m[1] = 0;
    m[2] = 0x00028001; m[3] = 8; m[4] = 0; m[5] = 0; m[6] = 3;
    m[7] = 0;
    mbox_call(m);

    /* SDHOST first, as Linux and Circle do on the Pi 3: the EMMC
     * controller is then free for the wifi chip (GPIO 34-39). Proven on
     * the real 3B+ on 2026-11-24 (card_test: reads and writes the same
     * as EMMC) once its clock was set the way the firmware expects.
     * EMMC is tried if SDHOST cannot read the card. `sd=emmc` in the
     * card's cmdline.txt (the firmware hands it over) puts EMMC first,
     * a way back that needs only another computer. */
    int order[2] = { 1, 0 };
    if (cmdline_has("sd=emmc")) { order[0] = 0; order[1] = 1; }
    for (int i = 0; i < 2; i++) {
        int rc = order[i] ? pi_block_init_sdhost(out) : pi_block_init_emmc(out);
        int bs = rc == 0 && has_boot_sector(out);
        size_t l = strlen(pi_block_why);
        if (i == 0) l = 0;
        snprintf(pi_block_why + l, sizeof pi_block_why - l, "%s%s %s", i ? "; " : "",
                 order[i] ? "SDHOST" : "EMMC",
                 rc ? "did not start" : bs ? "ok" : "started, sector 0 not a boot sector");
        if (bs) {
            if (via) *via = order[i] ? "SDHOST" : "EMMC";
            return 0;
        }
    }
    return -1;
}
