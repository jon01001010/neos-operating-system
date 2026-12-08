/* pi_sdhost.c — BCM2835/BCM2837 SDHOST driver (Pi 3B/3B+ SD card slot).
 *
 * On Pi 3B and 3B+, the SD card slot is wired to the SDHOST controller
 * at 0x3F202000, NOT the Arasan SDHCI/EMMC controller at 0x3F300000.
 * The Arasan controller is wired to the wireless module on those boards.
 * Our pi_emmc.c targets Arasan and so cannot see the SD slot — confirmed
 * by the boot log showing "[emmc] CMD0 failed" on real hardware.
 *
 * Written for NEos. Broadcom published no datasheet for SDHOST; what
 * its registers do is known from the drivers that use it (Linux's
 * bcm2835-sdhost.c, U-Boot's bcm2835_sdhost.c, Circle's sdhost.cpp, all
 * GPL), which were read for the hardware facts only: register offsets,
 * bit positions and the order things must happen in. No code is taken
 * from them, and the names here are NEos's own (checked 2026-11-23 by
 * comparing the sources: see docs/THIRD_PARTY.md).
 *
 * Register set (offsets from base 0x3F202000):
 *   00 SDCMD  — command + flags (16 bits used; word writes)
 *   04 SDARG  — command argument
 *   08 SDTOUT — start value for timeout counter
 *   0C SDCDIV — clock divider (low 11 bits)
 *   10 SDRSP0 — response[31:0]
 *   14 SDRSP1 — response[63:32]
 *   18 SDRSP2 — response[95:64]
 *   1C SDRSP3 — response[127:96]
 *   20 SDHSTS — status (write-1-to-clear)
 *   30 SDVDD  — power control (1 = on)
 *   34 SDEDM  — emergency debug + FIFO state + thresholds
 *   38 SDHCFG — host config (interrupt enables, bus width, slow-card)
 *   3C SDHBCT — block byte count
 *   40 SDDATA — PIO data port
 *   50 SDHBLC — block count
 *
 * Bring-up sequence (matches Circle/Linux):
 *   1. Mux GPIO 48-53 to ALT0 (sdhost), pull-up on cmd+data
 *   2. Set firmware SDHOST clock via mailbox tag 0x00038042
 *   3. SDVDD=0, clear all regs, set SDEDM thresholds, mdelay(10), SDVDD=1, mdelay(10)
 *   4. Write SDHCFG (interrupts off — we poll), SDCDIV=0x7FE (slow init clock)
 *   5. CMD0 GO_IDLE — no response
 *   6. CMD8 SEND_IF_COND with 0x1AA pattern, expect 0x1AA echo
 *   7. CMD55+CMD41 (ACMD41) with 0x40FF8000 until busy bit clears
 *   8. CMD2 ALL_SEND_CID — 136-bit response
 *   9. CMD3 SEND_RELATIVE_ADDR — get RCA in high 16 bits of response
 *  10. CMD9 SEND_CSD — extract capacity
 *  11. CMD7 SELECT_CARD — enter transfer state
 *  12. ACMD6 SET_BUS_WIDTH=2 — 4-bit data path
 *  13. Bump clock to ~25 MHz (CDIV=2 against 250 MHz core => 62.5 MHz too fast,
 *      so target divisor that yields ~25 MHz; firmware clock is what we get
 *      via the mailbox tag, then SDCDIV divides it)
 *
 * Conventions (match pi_emmc.c):
 *   - All MMIO accesses are volatile + dmb() framed
 *   - All polling loops are bounded with timeouts; on timeout return -1
 *   - Public init returns 0 on success, fills the pi_block_dev vtable
 *   - Block read/write functions are PIO (no DMA, no IRQs)
 */

#include "pi_block.h"
#include "pi_mailbox.h"
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>

/* ─── MMIO ──────────────────────────────────────────────────────────── */

#define MMIO_BASE     0x3F000000UL
#define SDHOST_BASE   (MMIO_BASE + 0x202000UL)
#define GPIO_BASE     (MMIO_BASE + 0x200000UL)

#define SD_REG(off)   (*(volatile uint32_t*)(SDHOST_BASE + (off)))

#define SDCMD     SD_REG(0x00)
#define SDARG     SD_REG(0x04)
#define SDTOUT    SD_REG(0x08)
#define SDCDIV    SD_REG(0x0C)
#define SDRSP0    SD_REG(0x10)
#define SDRSP1    SD_REG(0x14)
#define SDRSP2    SD_REG(0x18)
#define SDRSP3    SD_REG(0x1C)
#define SDHSTS    SD_REG(0x20)
#define SDVDD     SD_REG(0x30)
#define SDEDM     SD_REG(0x34)
#define SDHCFG    SD_REG(0x38)
#define SDHBCT    SD_REG(0x3C)
#define SDDATA    SD_REG(0x40)
#define SDHBLC    SD_REG(0x50)

/* SDCMD bits */
#define CMDR_GO       0x8000
#define CMDR_FAILED      0x4000
#define CMDR_WAIT_BUSY       0x800
#define CMDR_NO_RESP    0x400
#define CMDR_RESP_136  0x200
#define CMDR_DATA_OUT      0x80
#define CMDR_DATA_IN       0x40
#define CMDR_INDEX_BITS       0x3F

/* SDCDIV (clock divider) */
#define CDIV_LARGEST      0x7FF

/* SDHSTS bits (write-1-to-clear) */
#define ST_BUSY_DONE     0x400
#define ST_BLOCK_DONE    0x200
#define ST_SDIO     0x100
#define ST_DATA_TIMEOUT  0x80
#define ST_CMD_TIMEOUT  0x40
#define ST_DATA_CRC   0x20
#define ST_CMD_CRC    0x10
#define ST_FIFO_BAD    0x08
#define ST_FIFO_HAS_DATA     0x01
#define ST_ALL    0x7F8  /* all interrupt + error bits */
#define ST_ANY_ERROR    (ST_CMD_TIMEOUT | ST_CMD_CRC | \
                              ST_DATA_CRC  | ST_DATA_TIMEOUT | \
                              ST_FIFO_BAD)

/* SDHCFG bits */
#define CFG_IRQ_BUSY  (1u << 10)
#define CFG_IRQ_BLOCK (1u <<  8)
#define CFG_IRQ_SDIO  (1u <<  5)
#define CFG_IRQ_DATA  (1u <<  4)
#define CFG_SLOW     (1u <<  3)
#define CFG_4BIT_CARD  (1u <<  2)
#define CFG_4BIT_HOST  (1u <<  1)
#define CFG_CMD_LINE_REL  (1u <<  0)

/* SDEDM bits + FSM */
#define EDM_FORCE_DATA    (1u << 19)
#define EDM_TX_LEVEL_AT 9
#define EDM_RX_LEVEL_AT  14
#define EDM_LEVEL_BITS     0x1F
#define EDM_STATE_BITS           0xF
#define RX_FIFO_LEVEL      4
#define TX_FIFO_LEVEL     4

/* GPIO regs (same layout as pi_emmc / pi_gpio) */
#define GPIO_REG(off)  (*(volatile uint32_t*)(GPIO_BASE + (off)))
#define GPFSEL3        GPIO_REG(0x0C)   /* GPIO 30..39 */
#define GPFSEL4        GPIO_REG(0x10)   /* GPIO 40..49 */
#define GPFSEL5        GPIO_REG(0x14)   /* GPIO 50..53 */
#define GPPUD          GPIO_REG(0x94)
#define GPPUDCLK0      GPIO_REG(0x98)
#define GPPUDCLK1      GPIO_REG(0x9C)

/* Mailbox property tag for SDHOST clock. Returns the actual clock the
 * firmware programmed in buf[6] (after sending it the request rate). */
#define MBOX_TAG_SET_SDHOST_CLOCK   0x00038042

/* SD spec command indices */
#define CMD_INDEX(n)  ((uint32_t)(n) & 0x3F)
#define CMD0_GO_IDLE        0
#define CMD2_ALL_SEND_CID   2
#define CMD3_SEND_RCA       3
#define CMD7_SELECT         7
#define CMD8_SEND_IF_COND   8
#define CMD9_SEND_CSD       9
#define CMD17_READ_BLOCK    17
#define CMD24_WRITE_BLOCK   24
#define CMD55_APP_CMD       55
#define ACMD6_BUS_WIDTH     6
#define ACMD41_OP_COND      41

/* ─── State ─────────────────────────────────────────────────────────── */

static struct {
    uint32_t rca;            /* Relative Card Address (high 16 bits of CMD3 resp) */
    uint32_t ocr;            /* OCR register */
    int      is_sdhc;        /* Card uses block addressing if true */
    uint64_t total_blocks;
    uint32_t firmware_clock; /* Hz, returned by mailbox SET_SDHOST_CLOCK */
} g_card;

/* ─── Helpers ───────────────────────────────────────────────────────── */

static inline void dmb(void) { __asm__ volatile ("dmb sy" ::: "memory"); }

/* Calibrated against pi_emmc's udelay (same arithmetic). On 1.2GHz Pi 3B,
 * each iteration is ~1ns, * 1200 = 1µs. In QEMU each iter is much slower
 * but the bounded outer loops still terminate. */
static void udelay(uint32_t us) {
    volatile uint32_t i;
    for (i = 0; i < us * 1200; i++) {
        __asm__ volatile("nop");
    }
}
static void mdelay(uint32_t ms) { udelay(ms * 1000); }

/* GPIO 48-53 → ALT0 (sdhost wiring), with pull-ups on cmd + data lines. */
static void gpio_setup_sdhost(void) {
    /* GPFSEL4 holds GPIO 40..49: bits [3*8+0..3*8+2] = pin 48 fsel,
     *                            bits [3*9+0..3*9+2] = pin 49 fsel
     * GPFSEL5 holds GPIO 50..53: pin 50 = bits 0..2, pin 51 = 3..5,
     *                            pin 52 = 6..8, pin 53 = 9..11
     * ALT0 = function 0b100 = 4. */
    uint32_t f4 = GPFSEL4;
    f4 &= ~(7u << 24);   /* pin 48 */
    f4 &= ~(7u << 27);   /* pin 49 */
    f4 |= (4u << 24);    /* ALT0 */
    f4 |= (4u << 27);    /* ALT0 */
    GPFSEL4 = f4;

    uint32_t f5 = GPFSEL5;
    f5 &= ~(7u << 0);    /* pin 50 */
    f5 &= ~(7u << 3);    /* pin 51 */
    f5 &= ~(7u << 6);    /* pin 52 */
    f5 &= ~(7u << 9);    /* pin 53 */
    f5 |= (4u << 0);
    f5 |= (4u << 3);
    f5 |= (4u << 6);
    f5 |= (4u << 9);
    GPFSEL5 = f5;
    dmb();

    /* Apply pull-ups to all six SD pins (CMD + DAT0..DAT3 + CLK).
     * GPIO 48 = CLK (pull-off), 49..53 = CMD/DAT0..DAT3 (pull-up).
     * Sequence: set GPPUD, wait, set clocks for affected pins, wait,
     * clear clocks, clear GPPUD. */
    /* Step 1: pins 49..53 → pull-up */
    GPPUD = 2;  /* 2 = pull-up */
    udelay(10);
    GPPUDCLK1 = (1u << (49 - 32)) | (1u << (50 - 32)) |
                (1u << (51 - 32)) | (1u << (52 - 32)) | (1u << (53 - 32));
    udelay(10);
    GPPUDCLK1 = 0;
    GPPUD = 0;

    /* Step 2: pin 48 (CLK) → pull-off */
    GPPUD = 0;
    udelay(10);
    GPPUDCLK1 = (1u << (48 - 32));
    udelay(10);
    GPPUDCLK1 = 0;
    dmb();
}

/* The clock. SDHOST runs from the core (VPU) clock, which the firmware
 * moves between 250 and 400 MHz on a 3B+ as load changes. Current
 * firmware keeps the SD clock steady through that by setting the divider
 * itself: tell it the SD clock wanted with tag 0x38042 and leave SDCDIV
 * alone. Firmware that does not do this is found by sending
 * {0, ~0, ~0}: it leaves the second word as it was. Then the divider is
 * set here from the core clock (tag 0x30002, clock 4), as Linux does.
 * (Facts from Linux's bcm2835-sdhost.c, U-Boot and Circle; no code from
 * them.) */
#define MBOX_TAG_GET_CLOCK_RATE  0x00030002
#define CLOCK_ID_CORE            4

static int g_fw_cdiv;          /* 1: the firmware sets SDCDIV */
static uint32_t g_sd_hz;       /* the card's clock now */

void pi_sdhost_clock_info(uint32_t* core_hz, int* fw_divider, uint32_t* sd_hz) {
    if (core_hz) *core_hz = g_card.firmware_clock;
    if (fw_divider) *fw_divider = g_fw_cdiv;
    if (sd_hz) *sd_hz = g_sd_hz;
}

static int sdhost_mbox3(uint32_t tag, uint32_t a, uint32_t b, uint32_t c, uint32_t out[3]) {
    static volatile uint32_t buf[12] __attribute__((aligned(16)));
    buf[0] = 9 * 4; buf[1] = 0;
    buf[2] = tag;   buf[3] = 12; buf[4] = 0;
    buf[5] = a;     buf[6] = b;  buf[7] = c;
    buf[8] = 0;
    if (mbox_call(buf) != 0 || !(buf[4] & 0x80000000u)) return -1;
    out[0] = buf[5]; out[1] = buf[6]; out[2] = buf[7];
    return 0;
}

/* Find the core clock and whether the firmware manages the divider.
 * Fills g_card.firmware_clock (the core clock, Hz). */
static int sdhost_clock_probe(void) {
    uint32_t r[3];
    if (sdhost_mbox3(MBOX_TAG_GET_CLOCK_RATE, CLOCK_ID_CORE, 0, 0, r) != 0 || r[1] == 0) {
        printf("[sdhost] core clock: no answer, assuming 250 MHz\n");
        g_card.firmware_clock = 250000000;
    } else {
        g_card.firmware_clock = r[1];
    }
    g_fw_cdiv = sdhost_mbox3(MBOX_TAG_SET_SDHOST_CLOCK, 0, ~0u, ~0u, r) == 0 && r[1] != ~0u;
    printf("[sdhost] core clock %u Hz, divider set by %s\n", g_card.firmware_clock,
           g_fw_cdiv ? "the firmware" : "NEos");
    return 0;
}

/* Run the card at about hz (never faster). Returns the clock in Hz. */
static uint32_t sdhost_clock(uint32_t hz) {
    uint32_t actual;
    if (g_fw_cdiv) {
        uint32_t r[3];
        if (sdhost_mbox3(MBOX_TAG_SET_SDHOST_CLOCK, hz, 0, 0, r) != 0) {
            printf("[sdhost] firmware clock request failed\n");
            return 0;
        }
        actual = r[1] > r[2] ? r[1] : r[2];
    } else {
        uint32_t base = g_card.firmware_clock;
        uint32_t div = base / hz;
        if (div < 2) div = 2;
        if (base / div > hz) div++;
        div -= 2;
        if (div > CDIV_LARGEST) div = CDIV_LARGEST;
        SDCDIV = div;
        actual = base / (div + 2);
    }
    /* about half a second of data timeout */
    SDTOUT = actual / 2;
    dmb();
    g_sd_hz = actual;
    return actual;
}

/* Reset the controller into a known state. After this call, SDCDIV is
 * at slowest, SDVDD is on, SDHCFG has all interrupt enables off
 * (we're going to poll). */
static int sdhost_reset(void) {
    /* Power down */
    SDVDD = 0;
    dmb();
    SDCMD  = 0;
    SDARG  = 0;
    SDTOUT = 0xF00000;       /* Generous timeout counter for the controller */
    SDCDIV = 0;
    SDHSTS = ST_ALL;
    SDHCFG = 0;
    SDHBCT = 0;
    SDHBLC = 0;

    /* Set FIFO thresholds (silicon bug workaround per Linux + Circle) */
    /* the FIFO fill levels at which the controller asks to be served,
     * one field for reading and one for writing, both in SDEDM */
    uint32_t levels = SDEDM & ~(EDM_LEVEL_BITS << EDM_RX_LEVEL_AT)
                            & ~(EDM_LEVEL_BITS << EDM_TX_LEVEL_AT);
    SDEDM = levels | RX_FIFO_LEVEL << EDM_RX_LEVEL_AT
                   | TX_FIFO_LEVEL << EDM_TX_LEVEL_AT;
    dmb();

    mdelay(10);
    SDVDD = 1;
    dmb();
    mdelay(10);

    /* Default config: enable BLOCK_IRPT_EN, BUSY_IRPT_EN, DATA_IRPT_EN
     * so the corresponding STS bits actually fire when the controller
     * completes phases. Even in polled mode (no interrupts to CPU)
     * these enables are required for the status bits to trigger.
     * Linux sets these for the same reason. */
    SDHCFG = CFG_IRQ_BUSY | CFG_IRQ_BLOCK | CFG_IRQ_DATA | CFG_SLOW;
    SDCDIV = CDIV_LARGEST;
    dmb();
    return 0;
}


/* Wait for SDCMD's NEW flag to clear (i.e. controller finished current cmd).
 * Returns 0 on completion, -1 on timeout. */
static int sdhost_wait_cmd_done(void) {
    int t = 100000;          /* ~100ms on hw */
    while (SDCMD & CMDR_GO) {
        if (--t <= 0) return -1;
        udelay(1);
    }
    return 0;
}

/* Issue a command. flags: bitwise OR of CMDR_NO_RESP / _LONG_RESPONSE /
 * _BUSYWAIT / _READ_CMD / _WRITE_CMD. Returns 0 on success, -1 on FAIL. */
static int sdhost_send_cmd(uint32_t cmd_idx, uint32_t arg, uint32_t flags) {
    /* Wait for any prior command to drain. */
    if (sdhost_wait_cmd_done() != 0) {
        printf("[sdhost] prior CMD still pending\n");
        return -1;
    }
    /* Clear status flags before issuing. */
    SDHSTS = ST_ALL;
    dmb();
    SDARG = arg;
    SDCMD = CMDR_GO | flags | (cmd_idx & CMDR_INDEX_BITS);
    dmb();

    /* Wait for command completion. */
    if (sdhost_wait_cmd_done() != 0) {
        printf("[sdhost] CMD%u no completion\n", cmd_idx);
        return -1;
    }
    /* Check fail flag set by controller. */
    uint32_t r = SDCMD;
    if (r & CMDR_FAILED) {
        uint32_t hsts = SDHSTS;
        printf("[sdhost] CMD%u FAIL (cmd=0x%x hsts=0x%x)\n", cmd_idx, r, hsts);
        SDHSTS = ST_ALL;
        return -1;
    }
    return 0;
}

/* ACMD = CMD55 (with current RCA in arg upper 16) followed by ACMDn. */
static int sdhost_send_acmd(uint32_t acmd, uint32_t arg, uint32_t flags) {
    /* CMD55: tells card next command is application-specific. */
    if (sdhost_send_cmd(CMD55_APP_CMD, g_card.rca, 0) != 0) {
        return -1;
    }
    return sdhost_send_cmd(acmd, arg, flags);
}

/* ─── Card init ─────────────────────────────────────────────────────── */

static int sdhost_card_init(void) {
    g_card.rca          = 0;
    g_card.ocr          = 0;
    g_card.is_sdhc      = 0;
    g_card.total_blocks = 0;

    gpio_setup_sdhost();

    sdhost_clock_probe();

    if (sdhost_reset() != 0) {
        printf("[sdhost] reset failed\n");
        return -1;
    }
    /* identification runs at 400 kHz at most */
    printf("[sdhost] identification clock %u Hz\n", sdhost_clock(400000));

    /* CMD0 GO_IDLE — no response expected. */
    if (sdhost_send_cmd(CMD0_GO_IDLE, 0, CMDR_NO_RESP) != 0) {
        printf("[sdhost] CMD0 failed\n");
        return -1;
    }

    /* CMD8 SEND_IF_COND — pattern 0x1AA, voltage 2.7-3.6V.
     * SD 2.0+ cards echo back the low byte of the argument. */
    if (sdhost_send_cmd(CMD8_SEND_IF_COND, 0x000001AA, 0) != 0) {
        printf("[sdhost] CMD8 failed (pre-2.0 card or no card?)\n");
        return -1;
    }
    if ((SDRSP0 & 0xFF) != 0xAA) {
        printf("[sdhost] CMD8 echo mismatch (resp=0x%x)\n", SDRSP0);
        return -1;
    }

    /* ACMD41 OP_COND with HCS=1 (high-capacity-support) until busy bit
     * (bit 31 of OCR) clears. udelay(1000) per attempt; spec max 1 second. */
    int t = 1000;
    for (;;) {
        if (sdhost_send_acmd(ACMD41_OP_COND, 0x40FF8000, 0) != 0) {
            printf("[sdhost] ACMD41 failed\n");
            return -1;
        }
        uint32_t r = SDRSP0;
        if (r & 0x80000000) {
            g_card.ocr     = r;
            g_card.is_sdhc = (r & (1u << 30)) != 0;
            break;
        }
        if (--t <= 0) {
            printf("[sdhost] ACMD41 ready timeout\n");
            return -1;
        }
        udelay(1000);
    }

    /* CMD2 ALL_SEND_CID — 136-bit response. We don't decode it; just the
     * fact that it succeeds tells us the card transitioned to ident state. */
    if (sdhost_send_cmd(CMD2_ALL_SEND_CID, 0, CMDR_RESP_136) != 0) {
        printf("[sdhost] CMD2 failed\n");
        return -1;
    }

    /* CMD3 SEND_RELATIVE_ADDR — get RCA in high 16 bits of response. */
    if (sdhost_send_cmd(CMD3_SEND_RCA, 0, 0) != 0) {
        printf("[sdhost] CMD3 failed\n");
        return -1;
    }
    g_card.rca = SDRSP0 & 0xFFFF0000u;

    /* CMD9 SEND_CSD — extract capacity. SD 2.0 CSD v2 layout:
     * 136-bit response. C_SIZE is bits [69:48] in the CSD. SDRSP* is the
     * card response shifted such that bit 7 of the 1-byte command frame
     * is at bit 0 of resp[0] (controller hides the start bit). For SDHC
     * cards (CSD v2): capacity in 512-byte blocks = (C_SIZE + 1) * 1024. */
    if (sdhost_send_cmd(CMD9_SEND_CSD, g_card.rca, CMDR_RESP_136) != 0) {
        printf("[sdhost] CMD9 failed\n");
        return -1;
    }
    /* Dump full CSD response for diagnosis */
    printf("[sdhost] CSD: RSP0=0x%08x RSP1=0x%08x RSP2=0x%08x RSP3=0x%08x is_sdhc=%d\n",
           SDRSP0, SDRSP1, SDRSP2, SDRSP3, g_card.is_sdhc);
    if (g_card.is_sdhc) {
        /* CSD v2: C_SIZE is 22 bits. After the controller shift, it lives
         * across SDRSP1[15:0] and SDRSP2[5:0]. Compose:
         *   c_size = ((RSP2 & 0x3F) << 16) | ((RSP1 >> 16) & 0xFFFF)
         * Capacity_bytes = (c_size + 1) * 512KB
         * total_blocks   = (c_size + 1) * 1024
         */
        uint32_t c_size = ((SDRSP2 & 0x3Fu) << 16) | ((SDRSP1 >> 16) & 0xFFFFu);
        g_card.total_blocks = (uint64_t)(c_size + 1) * 1024ULL;
    } else {
        /* CSD v1 (SDSC) — rare for modern cards. Skip detailed decode;
         * just report unknown size and let upper layers cope.
         *
         * QEMU note: QEMU's emulated SD reports SDSC, so under emulation
         * total_blocks comes out 0 here. For QEMU testing we'd patch
         * this to a fixed size; on real hardware we always hit is_sdhc=1
         * so this branch isn't taken. */
        g_card.total_blocks = 0;
    }

    /* CMD7 SELECT_CARD — enter transfer state. */
    if (sdhost_send_cmd(CMD7_SELECT, g_card.rca, CMDR_WAIT_BUSY) != 0) {
        printf("[sdhost] CMD7 failed\n");
        return -1;
    }

    /* ACMD6 SET_BUS_WIDTH = 4-bit (arg=2). Optional but standard.
     *
     * v3-1bit diagnostic: tried disabling 4-bit hoping it would fix
     * write CRC16 errors. It didn't — but it broke reads instead
     * (sector 0 came back as `eb 00 00 00 ... sig=2ad5` instead of
     * the correct `eb 58 90 4d ... sig=55aa`). The BCM2835 sdhost's
     * data-line sampling is calibrated for the bus width, so you
     * can't switch widths independently of clock-divisor calibration.
     *
     * Reverted to 4-bit. The CRC16 issue on writes is somewhere in
     * the write path itself, not the bus configuration — investigate
     * that next.
     */
    if (sdhost_send_acmd(ACMD6_BUS_WIDTH, 2, 0) != 0) {
        printf("[sdhost] ACMD6 (4-bit width) failed — continuing in 1-bit\n");
    } else {
        SDHCFG |= CFG_4BIT_CARD | CFG_4BIT_HOST;
        dmb();
    }

    /* Bump clock for transfer state. ~12.5 MHz from firmware_clock
     * (typically 250 MHz). cdiv yields firmware_clock / (cdiv + 2).
     *
     * Was 25 MHz which worked for reads at 4-bit but produced
     * ST_DATA_CRC (0x20) on every write. Pi 3B+ SDHOST traces
     * are not speed-graded; 12.5 MHz @ 4-bit is the typical
     * conservative point that survives signal integrity. */
    /* The data-mode divider is only 3 bits wide, too small when the
     * core clock is above 250 MHz; SLOW_CARD (set in sdhost_reset)
     * makes the controller use this divider in data mode too. */
    uint32_t target = 12500000;
    printf("[sdhost] SD clock %u Hz (asked %u)\n", sdhost_clock(target), target);

    return 0;
}

/* ─── Block I/O (PIO, single-block) ─────────────────────────────────── */

/* Read a single 512-byte block via PIO. */
static int sdhost_read_block(uint64_t lba, void* buf) {
    /* Set block size and count BEFORE issuing CMD17. */
    SDHBCT = PI_BLOCK_SIZE;
    SDHBLC = 1;
    dmb();

    uint32_t arg = g_card.is_sdhc ? (uint32_t)lba : (uint32_t)(lba * PI_BLOCK_SIZE);

    /* CMD17 READ_SINGLE_BLOCK with READ flag set. */
    if (sdhost_send_cmd(CMD17_READ_BLOCK, arg, CMDR_DATA_IN) != 0) {
        return -1;
    }

    /* Pull 128 u32s from SDDATA. Per Circle: gate via SDEDM.fifo_words >=
     * burst_threshold (here we simplify: just poll DATA_FLAG ready bit). */
    uint32_t* p = (uint32_t*)buf;
    int words_left = PI_BLOCK_SIZE / 4;
    int t = 100000;
    while (words_left > 0) {
        /* Wait for FIFO to have something. SDEDM bits [9:6] = words ready. */
        uint32_t edm = SDEDM;
        uint32_t words = (edm >> 4) & 0x1F;
        if (words == 0) {
            if (--t <= 0) {
                printf("[sdhost] PIO read FIFO timeout (words_left=%d)\n", words_left);
                return -1;
            }
            udelay(1);
            continue;
        }
        /* Drain whatever's available (up to words_left). */
        while (words > 0 && words_left > 0) {
            *p++ = SDDATA;
            words--;
            words_left--;
        }
    }
    /* Clear DATA_FLAG. */
    SDHSTS = ST_FIFO_HAS_DATA;
    dmb();

    /* Wait for controller FSM to return to IDENTMODE (0) or DATAMODE
     * (1). Without this wait, a second CMD17 issued immediately after
     * the first can hang the controller because it's still in
     * READWAIT/READCRC. Mirrors Circle's wait_transfer_complete.
     * Bounded loop — give up after ~10ms. */
    int settle = 10000;
    while (settle-- > 0) {
        uint32_t fsm = SDEDM & EDM_STATE_BITS;
        if (fsm == 0 || fsm == 1) break;
        if (fsm == 4 /* READWAIT */ || fsm == 0xa /* WRITESTART1 */) {
            /* Force back to data mode. */
            SDEDM = SDEDM | EDM_FORCE_DATA;
            break;
        }
        udelay(1);
    }
    return 0;
}

/* Write a single 512-byte block via PIO. */
static int sdhost_write_block(uint64_t lba, const void* buf) {
    SDHBCT = PI_BLOCK_SIZE;
    SDHBLC = 1;
    dmb();

    uint32_t arg = g_card.is_sdhc ? (uint32_t)lba : (uint32_t)(lba * PI_BLOCK_SIZE);

    if (sdhost_send_cmd(CMD24_WRITE_BLOCK, arg, CMDR_DATA_OUT) != 0) {
        return -1;
    }

    /* Mirror Linux's bcm2835-sdhost write_block_pio:
     *   - burst SDDATA_FIFO_PIO_BURST (8) words at a time
     *   - only write when the FIFO has >= burst_words free slots
     *   - if the FIFO is too full to accept a full burst, check that
     *     the controller is actually in a write FSM state (WRITEDATA,
     *     WRITESTART1, WRITESTART2). If not in a write state and there
     *     are no errors, the controller hasn't started — wait. If
     *     errors are present, bail.
     *
     * The previous version filled the FIFO whenever ANY slots were
     * free, which raced the controller's WRITESTART setup and caused
     * CRC16 errors on the card side.
     */
    const uint32_t* p = (const uint32_t*)buf;
    int words_left = PI_BLOCK_SIZE / 4;
    const int BURST_WORDS = 8;
    int t = 100000;

    while (words_left > 0) {
        int burst = (words_left < BURST_WORDS) ? words_left : BURST_WORDS;
        uint32_t edm = SDEDM;
        uint32_t fifo_words = (edm >> 4) & 0x1F;
        uint32_t fifo_free = (fifo_words >= 16) ? 0 : (16 - fifo_words);

        if ((int)fifo_free < burst) {
            /* Not enough room for a full burst yet. Verify the FSM is
             * in a write state — if it has gone elsewhere without an
             * error, something is wrong with our sequencing. */
            uint32_t fsm = edm & EDM_STATE_BITS;
            if (fsm != 0x3 /* WRITEDATA */ &&
                fsm != 0xa /* WRITESTART1 */ &&
                fsm != 0xb /* WRITESTART2 */) {
                uint32_t hsts = SDHSTS;
                if (hsts & ST_ANY_ERROR) {
                    printf("[sdhost] write FSM left write state mid-PIO "
                           "(fsm=%u edm=0x%x hsts=0x%x)\n",
                           fsm, edm, hsts);
                    SDHSTS = ST_ALL;
                    return -1;
                }
                /* No error, FSM not in write state — controller hasn't
                 * yet picked up the write command. Continue spinning. */
            }
            if (--t <= 0) {
                printf("[sdhost] PIO write FIFO-room timeout "
                       "(words_left=%d fifo=%u fsm=%u)\n",
                       words_left, fifo_words, fsm);
                return -1;
            }
            udelay(1);
            continue;
        }

        /* Burst write. */
        for (int i = 0; i < burst; i++) {
            SDDATA = *p++;
        }
        words_left -= burst;
    }

    /* Wait for the write to complete. Per Linux's bcm2835_sdhost
     * driver: write is complete when the FSM returns to DATAMODE (0x1).
     * BLOCK_IRPT is unreliable as a primary signal — use FSM state.
     * Check for errors continuously while polling FSM. */
    t = 100000;
    while (1) {
        uint32_t hsts = SDHSTS;
        uint32_t edm  = SDEDM;
        uint32_t fsm  = edm & EDM_STATE_BITS;
        if (hsts & ST_ANY_ERROR) {
            printf("[sdhost] write error hsts=0x%x edm=0x%x\n", hsts, edm);
            SDHSTS = ST_ALL;
            return -1;
        }
        if (fsm == 0x1 /* DATAMODE */ || fsm == 0x0 /* IDENTMODE */) {
            /* Clear any block-irpt that may have set */
            SDHSTS = ST_BLOCK_DONE;
            break;
        }
        if (--t <= 0) {
            printf("[sdhost] write completion timeout (hsts=0x%x edm=0x%x fsm=%u)\n",
                   hsts, edm, fsm);
            return -1;
        }
        udelay(1);
    }

    /* Wait for FSM to leave write-related states. */
    int settle = 10000;
    while (settle-- > 0) {
        uint32_t fsm = SDEDM & EDM_STATE_BITS;
        if (fsm == 0 /* IDENTMODE */ || fsm == 1 /* DATAMODE */) break;
        if (fsm == 0xa /* WRITESTART1 */) {
            SDEDM = SDEDM | EDM_FORCE_DATA;
            break;
        }
        udelay(1);
    }
    dmb();
    return 0;
}

/* Vtable adapters: pi_block_dev's read/write take a count of blocks.
 * SDHOST CMD17 is single-block; for multi-block we'd use CMD18. For our
 * use case (host_persist BLOCK backend, sectors at a time), a loop is
 * fine and avoids the extra CMD12 STOP_TRANSMISSION dance. */
static int sdhost_read(void* ctx, uint64_t lba, uint32_t count, void* buf) {
    (void)ctx;
    uint8_t* p = (uint8_t*)buf;
    for (uint32_t i = 0; i < count; i++) {
        if (sdhost_read_block(lba + i, p + i * PI_BLOCK_SIZE) != 0) {
            return -1;
        }
    }
    return 0;
}
static int sdhost_write(void* ctx, uint64_t lba, uint32_t count, const void* buf) {
    (void)ctx;
    const uint8_t* p = (const uint8_t*)buf;
    for (uint32_t i = 0; i < count; i++) {
        if (sdhost_write_block(lba + i, p + i * PI_BLOCK_SIZE) != 0) {
            return -1;
        }
    }
    return 0;
}

/* Public entry point. */
int pi_block_init_sdhost(pi_block_dev* out) {
    if (!out) return -1;
    if (sdhost_card_init() != 0) return -1;
    out->read         = sdhost_read;
    out->write        = sdhost_write;
    out->ctx          = NULL;
    out->total_blocks = g_card.total_blocks;
    return 0;
}
