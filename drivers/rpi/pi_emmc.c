/* pi_emmc.c — BCM2837 EMMC (Arasan SDHCI) driver.
 *
 * The BCM2837 has a single Arasan SD host controller wired to the SD card
 * slot via GPIOs 48-53 (BCM numbering). The controller is largely SDHCI-
 * compliant with a few quirks called out below.
 *
 * Bring-up sequence (matches the SD Physical Layer Specification 2.0+):
 *
 *   1. Mux GPIOs 48-53 to ALT3 (SD interface).
 *   2. Reset the host controller (CONTROL1 SRST_HC bit).
 *   3. Set the SD clock to 400 kHz for identification.
 *   4. CMD0  GO_IDLE_STATE      — put any card into idle.
 *   5. CMD8  SEND_IF_COND       — declare we support SD 2.0+ voltage.
 *   6. ACMD41 (= CMD55+CMD41)   — poll until card is ready, get OCR.
 *      The HCS (high-capacity-support) bit in ACMD41 arg distinguishes
 *      SDHC/SDXC (block addressing) from SDSC (byte addressing).
 *   7. CMD2  ALL_SEND_CID       — get card identification.
 *   8. CMD3  SEND_RELATIVE_ADDR — get RCA (used in addressed commands).
 *   9. CMD9  SEND_CSD           — get card-specific data (capacity).
 *  10. CMD7  SELECT_CARD        — put selected card into transfer state.
 *  11. ACMD6 SET_BUS_WIDTH      — switch to 4-bit data path.
 *  12. Bump the clock to 25 MHz.
 *
 * After all that the card is in transfer state and we can issue:
 *   CMD17 READ_SINGLE_BLOCK
 *   CMD18 READ_MULTIPLE_BLOCK
 *   CMD24 WRITE_BLOCK
 *   CMD25 WRITE_MULTIPLE_BLOCK
 *
 * BCM2837 quirks worth knowing:
 *   - SLOTISR_VER reports the host controller version. Value 0x10001 on
 *     Pi 3B (host spec 1.0).
 *   - The CONTROL2 register has bits the spec doesn't define; we leave
 *     them at reset value.
 *   - CONTROL0 BUS_VOLTAGE bits are read-only; voltage is fixed at 3.3V.
 *   - We skip switching to high-speed (50 MHz) and UHS-I — 25 MHz at
 *     4-bit gives ~12.5 MB/s sustained, plenty for our use.
 *   - Data transfers use PIO, not DMA. The PIO data port (DATA at +0x20)
 *     reads/writes 4 bytes at a time. For a 512-byte block, that's 128
 *     reads. The controller's BUFFER_READ_READY/WRITE_READY interrupts
 *     gate when the FIFO is ready.
 *
 * References:
 *   - SD Physical Layer Spec 2.0/3.0 (free from sdcard.org)
 *   - BCM2835 ARM Peripherals datasheet § 5 (External Mass Media Controller)
 *   - SDHCI (Standard Host Controller Interface) spec
 *   - Circle's CEMMCDevice (https://github.com/rsta2/circle), the gold
 *     standard reference for Pi EMMC bring-up.
 *
 * Conventions in this file:
 *   - All register accesses are volatile + framed by dmb() barriers.
 *   - All wait loops have a timeout (in iterations of read+barrier)
 *     and return -1 on timeout.
 *   - All public functions return 0 on success, negative on error.
 *   - Logging via kprintf when EMMC_DEBUG is defined.
 */

#include "pi_block.h"
#include "pi_mailbox.h"
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>

/* All diagnostic output goes through printf, which is wired to UART0
 * via picolibc + the syscalls.c _write hook. */

/* ─── MMIO register map ──────────────────────────────────────────── */

#define MMIO_BASE    0x3F000000UL
#define EMMC_BASE    (MMIO_BASE + 0x300000)
#define GPIO_BASE    (MMIO_BASE + 0x200000)

#define EMMC_REG(off)  (*(volatile uint32_t*)(EMMC_BASE + (off)))

#define EMMC_ARG2          EMMC_REG(0x00)
#define EMMC_BLKSIZECNT    EMMC_REG(0x04)
#define EMMC_ARG1          EMMC_REG(0x08)
#define EMMC_CMDTM         EMMC_REG(0x0C)
#define EMMC_RESP0         EMMC_REG(0x10)
#define EMMC_RESP1         EMMC_REG(0x14)
#define EMMC_RESP2         EMMC_REG(0x18)
#define EMMC_RESP3         EMMC_REG(0x1C)
#define EMMC_DATA          EMMC_REG(0x20)
#define EMMC_STATUS        EMMC_REG(0x24)
#define EMMC_CONTROL0      EMMC_REG(0x28)
#define EMMC_CONTROL1      EMMC_REG(0x2C)
#define EMMC_INTERRUPT     EMMC_REG(0x30)
#define EMMC_IRPT_MASK     EMMC_REG(0x34)
#define EMMC_IRPT_EN       EMMC_REG(0x38)
#define EMMC_CONTROL2      EMMC_REG(0x3C)
#define EMMC_SLOTISR_VER   EMMC_REG(0xFC)

/* CMDTM bit fields */
#define CMD_NEED_APP        0x80000000   /* not a controller bit; our marker */
#define CMD_RSPNS_NONE      (0 << 16)
#define CMD_RSPNS_136       (1 << 16)
#define CMD_RSPNS_48        (2 << 16)
#define CMD_RSPNS_48_BUSY   (3 << 16)
#define CMD_CRCCHK_EN       (1 << 19)
#define CMD_IXCHK_EN        (1 << 20)
#define CMD_ISDATA          (1 << 21)
#define CMD_TYPE_NORMAL     (0 << 22)
#define CMD_INDEX(n)        ((n) << 24)
#define TM_BLKCNT_EN        (1 << 1)
#define TM_AUTO_CMD12       (1 << 2)
#define TM_DAT_DIR_HC       (0 << 4)   /* host→card (write) */
#define TM_DAT_DIR_CH       (1 << 4)   /* card→host (read) */
#define TM_MULTI_BLOCK      (1 << 5)

/* STATUS bits */
#define STATUS_CMD_INHIBIT  (1 << 0)
#define STATUS_DAT_INHIBIT  (1 << 1)
#define STATUS_DAT_ACTIVE   (1 << 2)
#define STATUS_WRITE_TRANS  (1 << 8)
#define STATUS_READ_TRANS   (1 << 9)
#define STATUS_BUF_WRITE_EN (1 << 10)
#define STATUS_BUF_READ_EN  (1 << 11)

/* CONTROL0 bits */
#define C0_HCTL_DWIDTH      (1 << 1)   /* 4-bit data path */
#define C0_HCTL_HS_EN       (1 << 2)
#define C0_HCTL_8BIT        (1 << 5)

/* CONTROL1 bits */
#define C1_CLK_INTLEN       (1 << 0)   /* internal clock enable */
#define C1_CLK_STABLE       (1 << 1)
#define C1_CLK_EN           (1 << 2)   /* SD clock enable */
#define C1_CLK_GENSEL       (1 << 5)
#define C1_CLK_FREQ_MS2(d)  (((d) & 0x300) >> 2)   /* upper 2 bits of 10-bit divider */
#define C1_CLK_FREQ8(d)     (((d) & 0xFF)  << 8)   /* lower 8 bits */
#define C1_DATA_TOUNIT(n)   ((n) << 16)
#define C1_SRST_HC          (1 << 24)
#define C1_SRST_CMD         (1 << 25)
#define C1_SRST_DATA        (1 << 26)

/* INTERRUPT bits (write 1 to clear) */
#define INT_CMD_DONE        (1 << 0)
#define INT_DATA_DONE       (1 << 1)
#define INT_BLOCK_GAP       (1 << 2)
#define INT_WRITE_RDY       (1 << 4)
#define INT_READ_RDY        (1 << 5)
#define INT_CARD            (1 << 8)
#define INT_ERR             (1 << 15)
#define INT_CTO_ERR         (1 << 16)
#define INT_CCRC_ERR        (1 << 17)
#define INT_CEND_ERR        (1 << 18)
#define INT_CBAD_ERR        (1 << 19)
#define INT_DTO_ERR         (1 << 20)
#define INT_DCRC_ERR        (1 << 21)
#define INT_DEND_ERR        (1 << 22)
#define INT_ACMD_ERR        (1 << 24)
#define INT_ALL_ERR         0x017F0000
#define INT_ALL_DONE        (INT_CMD_DONE | INT_DATA_DONE | INT_READ_RDY | INT_WRITE_RDY)

/* GPIO registers */
#define GPFSEL_REG(n)      (*(volatile uint32_t*)(GPIO_BASE + 0x00 + 4 * (n)))
#define GPPUD              (*(volatile uint32_t*)(GPIO_BASE + 0x94))
#define GPPUDCLK0          (*(volatile uint32_t*)(GPIO_BASE + 0x98))
#define GPPUDCLK1          (*(volatile uint32_t*)(GPIO_BASE + 0x9C))

/* ─── Memory barriers ──────────────────────────────────────────── */

static inline void dmb(void) {
    __asm__ volatile ("dmb sy" ::: "memory");
}

/* Spin a *very* rough microsecond-ish delay. The Pi 3B core runs around
 * 1.2 GHz; an empty loop iteration is roughly 1 cycle worth, so 1200
 * iterations is approx 1 µs. Used only in clock setup where exact timing
 * doesn't matter as long as we wait long enough. */
static void udelay(uint32_t us) {
    volatile uint32_t i;
    for (i = 0; i < us * 1200; i++) { __asm__ volatile ("nop"); }
}

/* ─── GPIO setup for SD lines ──────────────────────────────────── */

/* Configure GPIOs 48-53 to ALT3 (SD interface). On Pi 3B these pins are
 * routed to the SD card slot. Each GPFSEL register controls 10 GPIOs,
 * 3 bits each. ALT3 = 0b111 = 7. GPIOs 48-53 fall in GPFSEL4 (40-49)
 * for pins 48-49 and GPFSEL5 (50-59) for pins 50-53. */
static void gpio_setup_sd(void) {
    /* GPFSEL4 controls GPIO 40..49. We want 48 and 49 to ALT3.
     * Each is 3 bits; pin 48 is bits [26:24], pin 49 is bits [29:27]. */
    uint32_t g4 = GPFSEL_REG(4);
    g4 &= ~((7u << 24) | (7u << 27));     /* clear pin 48, 49 */
    g4 |=  ((7u << 24) | (7u << 27));     /* set both to ALT3 = 0b111 */
    GPFSEL_REG(4) = g4;

    /* GPFSEL5 controls GPIO 50..59. Pins 50, 51, 52, 53.
     * Pin 50 = bits [2:0], 51 = [5:3], 52 = [8:6], 53 = [11:9]. */
    uint32_t g5 = GPFSEL_REG(5);
    g5 &= ~((7u << 0) | (7u << 3) | (7u << 6) | (7u << 9));
    g5 |=  ((7u << 0) | (7u << 3) | (7u << 6) | (7u << 9));
    GPFSEL_REG(5) = g5;

    /* Enable pull-ups on the SD lines (CMD + DAT0..3 should be pulled up
     * per the SD spec; CLK is pulled down by the slot). Pull-up is value 2
     * in GPPUD. We need to clock the setting in via GPPUDCLK1 since pins
     * 48-53 are in the >= 32 range. */
    GPPUD = 2;
    udelay(150);
    GPPUDCLK1 = (1u << (48 - 32)) | (1u << (49 - 32)) | (1u << (50 - 32))
              | (1u << (51 - 32)) | (1u << (52 - 32)) | (1u << (53 - 32));
    udelay(150);
    GPPUD = 0;
    GPPUDCLK1 = 0;
    dmb();
}

/* ─── Mailbox: get EMMC clock rate ─────────────────────────────── */

/* Tag 0x00030002 = get clock rate; clock id 1 = EMMC clock.
 * Returns Hz, or 0 on failure. */
static uint32_t emmc_base_clock_hz(void) {
    static volatile uint32_t __attribute__((aligned(16))) m[8] = {
        8 * 4,          /* total bytes */
        0,              /* REQUEST */
        0x00030002,     /* tag: get clock rate */
        8,              /* response buffer size */
        0,              /* req/resp size code */
        1,              /* clock id 1 = EMMC */
        0,              /* response slot (Hz) */
        0,              /* end tag */
    };
    /* Reset request fields each call (we may be re-called) */
    m[1] = 0;
    m[4] = 0;
    m[5] = 1;   /* EMMC clock */
    m[6] = 0;
    if (mbox_call(m) != 0) return 0;
    return m[6];
}

/* ─── Clock control ────────────────────────────────────────────── */

/* Set the SD clock to approximately `target_hz`. The Arasan controller
 * uses a 10-bit divider where the actual SD clock = base_clock / (2*divisor).
 * Driver must:
 *   1. Disable SD clock.
 *   2. Pick smallest power-of-two divisor whose result <= target_hz.
 *   3. Wait for clock-stable.
 *   4. Re-enable SD clock.
 */
static int emmc_set_clock(uint32_t target_hz) {
    uint32_t base = emmc_base_clock_hz();
    if (base == 0) base = 200000000;   /* sensible fallback */

    /* Disable SD clock */
    EMMC_CONTROL1 &= ~C1_CLK_EN;
    dmb();
    udelay(10);

    /* Find smallest divisor d (power of 2 in legacy 10-bit format) such
     * that base / (2*d) <= target_hz. The hardware encodes "divide by 2*d"
     * as bits in C1_CLK_FREQ_MS2 / C1_CLK_FREQ8 split form. */
    uint32_t d;
    for (d = 1; d <= 0x3FF; d <<= 1) {
        if (base / (2 * d) <= target_hz) break;
    }
    if (d > 0x3FF) d = 0x3FF;

    uint32_t c1 = EMMC_CONTROL1;
    c1 &= ~0x0000FFE0;                  /* clear divider bits */
    c1 |= C1_CLK_FREQ8(d) | C1_CLK_FREQ_MS2(d);
    c1 |= C1_CLK_INTLEN;                /* internal clock on */
    c1 |= C1_DATA_TOUNIT(11);           /* timeout = 2^(11+13) base clocks */
    EMMC_CONTROL1 = c1;
    dmb();

    /* Wait for internal clock stable */
    int t = 10000;     /* QEMU-safe: 10ms with udelay(1) on hw */
    while (!(EMMC_CONTROL1 & C1_CLK_STABLE)) {
        if (--t <= 0) return -1;
        udelay(1);
    }

    /* Enable SD clock */
    EMMC_CONTROL1 |= C1_CLK_EN;
    dmb();
    udelay(10);
    return 0;
}

/* ─── Reset ────────────────────────────────────────────────────── */

static int emmc_reset(void) {
    /* Full host-controller reset. Clears every state bit. */
    EMMC_CONTROL0 = 0;
    EMMC_CONTROL1 = C1_SRST_HC;
    dmb();

    int t = 10000;     /* QEMU-safe: 10ms with udelay(1) on hw */
    while (EMMC_CONTROL1 & C1_SRST_HC) {
        if (--t <= 0) return -1;
        udelay(1);
    }

    /* After reset we get a clean controller. Enable interrupts we want
     * to poll, clear any sticky interrupt state.
     *
     * 2026-05-08: Was setting IRPT_MASK=0 (don't actually fire CPU IRQs
     * since we poll). bzt's known-good driver sets IRPT_MASK=0xFFFFFFFF
     * — same as IRPT_EN. Switching to match. The mask bits gate
     * propagation to the CPU IRQ line; we have IRQs masked at the GIC
     * level anyway. Setting all bits in MASK doesn't actually fire
     * IRQs; it just makes register state match what known-good drivers
     * use. */
    EMMC_INTERRUPT = 0xFFFFFFFF;       /* W1C: clear all */
    EMMC_IRPT_EN   = 0xFFFFFFFF;
    EMMC_IRPT_MASK = 0xFFFFFFFF;
    dmb();
    return 0;
}

/* ─── Command issue ────────────────────────────────────────────── */

/* Send a raw SD command. Returns 0 on success.
 *
 * `cmd`  — assembled CMDTM register value (CMD_INDEX(...) | CMD_RSPNS_* | …).
 * `arg`  — 32-bit command argument.
 *
 * Caller is responsible for:
 *   - knowing the response width (R1, R2, R3, R6, R7) and reading RESP0..3
 *   - waiting for any data phase to complete (issue_data_command does this)
 */
static int emmc_send_cmd(uint32_t cmd, uint32_t arg) {
    /* Wait for prior command to finish */
    int t = 50000;     /* QEMU-safe: 50ms with udelay(1) on hw */
    while (EMMC_STATUS & STATUS_CMD_INHIBIT) {
        if (--t <= 0) return -1;
        udelay(1);
    }
    /* If this command involves data, wait for data line too */
    if ((cmd & (CMD_RSPNS_48_BUSY | CMD_ISDATA))) {
        t = 50000;     /* QEMU-safe: 50ms with udelay(1) on hw */
        while (EMMC_STATUS & STATUS_DAT_INHIBIT) {
            if (--t <= 0) return -1;
            udelay(1);
        }
    }

    /* Clear any stale interrupts before issuing */
    EMMC_INTERRUPT = 0xFFFFFFFF;
    dmb();

    /* Submit */
    EMMC_ARG1 = arg;
    dmb();
    EMMC_CMDTM = cmd;
    dmb();

    /* Wait for CMD_DONE or error */
    t = 50000;     /* QEMU-safe: 50ms with udelay(1) on hw */
    uint32_t ints;
    for (;;) {
        ints = EMMC_INTERRUPT;
        if (ints & (INT_CMD_DONE | INT_ALL_ERR)) break;
        if (--t <= 0) return -1;
        udelay(1);
    }
    /* Acknowledge */
    EMMC_INTERRUPT = INT_CMD_DONE | INT_ALL_ERR;

    if (ints & INT_ALL_ERR) return -2;
    return 0;
}

/* ─── ACMD helper ──────────────────────────────────────────────── */

/* ACMDs are CMD55 with RCA in the upper 16 bits, followed by the actual
 * app-cmd. During init RCA is 0; after CMD3 we use the real RCA. */
static int emmc_send_acmd(uint32_t rca, uint32_t app_cmd, uint32_t arg) {
    /* CMD55: APP_CMD, R1, arg = RCA<<16 */
    if (emmc_send_cmd(CMD_INDEX(55) | CMD_RSPNS_48 | CMD_CRCCHK_EN | CMD_IXCHK_EN,
                      rca << 16) != 0) return -1;
    /* The app-cmd that follows */
    if (emmc_send_cmd(app_cmd, arg) != 0) return -2;
    return 0;
}

/* ─── Card init state machine ──────────────────────────────────── */

typedef struct {
    uint32_t  rca;             /* relative card address (from CMD3) */
    uint32_t  ocr;             /* operating conditions */
    uint32_t  cid[4];          /* card ID (CMD2) */
    uint32_t  csd[4];          /* card-specific data (CMD9) */
    uint64_t  total_blocks;    /* derived from CSD */
    int       is_sdhc;         /* high-capacity? (block addressing) */
    int       initialized;
} emmc_card;

static emmc_card g_card;

/* Power-on the SD card peripheral via mailbox property tag.
 *
 * On Pi 3B+ the firmware does not necessarily power up the SD slot
 * before our kernel runs (boot-time messages "pin SDCARD_CONTROL_POWER
 * not defined" / "pin EMMC_ENABLE not defined" suggest the firmware
 * has stub power-control on this board rev). Without explicit power-on,
 * CMD0 receives no card response, and the controller's CMD_DONE bit
 * never asserts.
 *
 * Mailbox tag 0x00028001 = SET_POWER_STATE.
 * Device ID 0x0           = SD card.
 * Requested state 0x3     = bit 0 ON + bit 1 WAIT_STABLE.
 *
 * Returns 0 on success (firmware reports power state == on), -1 on
 * any failure including mailbox transport error.
 */
static int emmc_power_on(void) {
    /* 16-byte aligned property buffer. 9 u32s used:
     *   [0] total size in bytes
     *   [1] req/resp code (0x00000000 = request)
     *   [2] tag id (0x00028001)
     *   [3] tag value buffer size (8 bytes — 2 u32s)
     *   [4] tag req/resp (0)
     *   [5] device id (0 = SD)
     *   [6] state (0x3 = ON | WAIT)
     *   [7] end tag (0)
     *   [8] padding for 16-byte alignment
     */
    static volatile uint32_t buf[9] __attribute__((aligned(16)));
    buf[0] = 9 * 4;
    buf[1] = 0x00000000;     /* request */
    buf[2] = 0x00028001;     /* SET_POWER_STATE */
    buf[3] = 8;              /* 2 u32s of value */
    buf[4] = 0;              /* tag is request */
    buf[5] = 0;              /* device id = SD card */
    buf[6] = 0x3;            /* state ON + WAIT_STABLE */
    buf[7] = 0;              /* end tag */
    buf[8] = 0;

    int rc = mbox_call(buf);
    if (rc != 0) {
        printf("[emmc] mbox power-on call failed rc=%d\n", rc);
        return -1;
    }
    /* Firmware writes back the actual state in buf[6]. Bit 0 must
     * read as 1 (powered) and bit 1 must read as 0 (not "device
     * does not exist"). */
    uint32_t state = buf[6];
    if ((state & 0x1) == 0) {
        printf("[emmc] mbox reports SD power not on (state=0x%x)\n", state);
        return -1;
    }
    if (state & 0x2) {
        printf("[emmc] mbox reports SD device not present (state=0x%x)\n", state);
        return -1;
    }
    return 0;
}

/* Returns 0 if a card is up and ready in transfer state; negative on
 * any failure. After this call you can issue CMD17/CMD18/CMD24. */
static int emmc_card_init(void) {
    /* Power-on (mailbox), then GPIO + reset + 400 kHz */
    if (emmc_power_on() != 0)     { printf("[emmc] power-on failed\n"); return -1; }
    gpio_setup_sd();
    if (emmc_reset() != 0)        { printf("[emmc] reset failed\n"); return -1; }
    if (emmc_set_clock(400000)!=0){ printf("[emmc] clock 400k failed\n"); return -1; }

    /* CMD0 GO_IDLE_STATE — no response */
    if (emmc_send_cmd(CMD_INDEX(0) | CMD_RSPNS_NONE, 0) != 0) {
        printf("[emmc] CMD0 failed\n"); return -1;
    }

    /* CMD8 SEND_IF_COND — voltage range 2.7-3.6V (pattern 0x1AA).
     * Required by SD 2.0+; cards that don't respond are pre-2.0 and
     * we don't support them. */
    if (emmc_send_cmd(CMD_INDEX(8) | CMD_RSPNS_48 | CMD_CRCCHK_EN | CMD_IXCHK_EN,
                      0x000001AA) != 0) {
        printf("[emmc] CMD8 failed (pre-2.0 card?)\n"); return -1;
    }
    if ((EMMC_RESP0 & 0xFF) != 0xAA) {
        printf("[emmc] CMD8 echo mismatch\n"); return -1;
    }

    /* ACMD41 with HCS=1 — initialize card, request high-capacity support.
     * Loop until card clears the busy bit (bit 31). */
    int t = 1000;       /* outer loop uses udelay(1000), so 1000 iters = 1s spec max */
    for (;;) {
        if (emmc_send_acmd(0, CMD_INDEX(41) | CMD_RSPNS_48,
                           0x40FF8000) != 0) {
            printf("[emmc] ACMD41 failed\n"); return -1;
        }
        uint32_t r = EMMC_RESP0;
        if (r & 0x80000000) {
            g_card.ocr = r;
            g_card.is_sdhc = (r & (1 << 30)) != 0;
            break;
        }
        if (--t <= 0) {
            printf("[emmc] ACMD41 ready timeout\n"); return -1;
        }
        udelay(1000);
    }

    /* CMD2 ALL_SEND_CID — 136-bit response */
    if (emmc_send_cmd(CMD_INDEX(2) | CMD_RSPNS_136 | CMD_CRCCHK_EN, 0) != 0) {
        printf("[emmc] CMD2 failed\n"); return -1;
    }
    g_card.cid[0] = EMMC_RESP0;
    g_card.cid[1] = EMMC_RESP1;
    g_card.cid[2] = EMMC_RESP2;
    g_card.cid[3] = EMMC_RESP3;

    /* CMD3 SEND_RELATIVE_ADDR — get RCA */
    if (emmc_send_cmd(CMD_INDEX(3) | CMD_RSPNS_48 | CMD_CRCCHK_EN | CMD_IXCHK_EN, 0) != 0) {
        printf("[emmc] CMD3 failed\n"); return -1;
    }
    g_card.rca = (EMMC_RESP0 >> 16) & 0xFFFF;

    /* CMD9 SEND_CSD — capacity calculation. */
    if (emmc_send_cmd(CMD_INDEX(9) | CMD_RSPNS_136 | CMD_CRCCHK_EN,
                      g_card.rca << 16) != 0) {
        printf("[emmc] CMD9 failed\n"); return -1;
    }
    g_card.csd[0] = EMMC_RESP0;
    g_card.csd[1] = EMMC_RESP1;
    g_card.csd[2] = EMMC_RESP2;
    g_card.csd[3] = EMMC_RESP3;

    /* Decode capacity. CSD v2 (high-capacity) for SDHC/SDXC.
     *
     * The SD controller delivers the response with the start-bit (bit 7
     * of the CSD's first byte) at bit 0 of resp0 — i.e., the controller
     * has shifted the raw 128-bit CSD register left by 8 bits and we
     * see only the top 120 bits split across resp0..resp3.
     *
     * Mapping: raw_csd_bit[N] is at resp_space_bit[N - 8].
     *   resp0 = resp_space[31:0]
     *   resp1 = resp_space[63:32]
     *   resp2 = resp_space[95:64]
     *   resp3 = resp_space[127:96]
     *
     * For CSD v2: C_SIZE is raw bits [69:48], i.e. resp_space [61:40],
     * which lives in resp1[29:8]:
     *   c_size = (resp1 >> 8) & 0x3FFFFF
     *
     * Capacity in 512-byte blocks = (C_SIZE + 1) * 1024.
     *
     * 2026-05-08: Earlier formula was wrong, producing total_blocks of
     * 4.2B on a 30GB card. Replaced with the correct bit extraction. */
    printf("[emmc] CSD: r0=0x%08x r1=0x%08x r2=0x%08x r3=0x%08x\n",
           g_card.csd[0], g_card.csd[1], g_card.csd[2], g_card.csd[3]);
    if (g_card.is_sdhc) {
        uint32_t c_size = (g_card.csd[1] >> 8) & 0x3FFFFFu;
        g_card.total_blocks = (uint64_t)(c_size + 1) * 1024ULL;
        printf("[emmc] c_size=%u (0x%x) total_blocks=%llu\n",
               c_size, c_size,
               (unsigned long long)g_card.total_blocks);
    } else {
        /* SDSC capacity calc — older cards. We probably won't see them
         * but keep the logic in case. C_SIZE in bits [73:62], C_SIZE_MULT
         * in [49:47], READ_BL_LEN in [83:80]. */
        uint32_t read_bl_len = (g_card.csd[2] >> 16) & 0xF;
        uint32_t c_size = ((g_card.csd[2] & 0x3FF) << 2)
                        | ((g_card.csd[1] >> 30) & 0x3);
        uint32_t c_size_mult = (g_card.csd[1] >> 15) & 0x7;
        uint32_t mult = 1u << (c_size_mult + 2);
        uint32_t blocknr = (c_size + 1) * mult;
        uint32_t block_len = 1u << read_bl_len;
        g_card.total_blocks = (uint64_t)blocknr * block_len / 512;
    }

    /* Bump clock to 25 MHz BEFORE CMD7 SELECT_CARD.
     *
     * 2026-05-08: bzt's known-good driver does this clock change
     * BEFORE entering the transfer state (before CMD7). We previously
     * did it after ACMD6. Moving to match bzt's order — Linux SDHCI
     * and Circle also clock-bump before CMD7. */
    if (emmc_set_clock(25000000) != 0) {
        printf("[emmc] clock 25M failed\n"); return -1;
    }

    /* CMD7 SELECT_CARD — RCA<<16, R1b (busy) */
    if (emmc_send_cmd(CMD_INDEX(7) | CMD_RSPNS_48_BUSY | CMD_CRCCHK_EN | CMD_IXCHK_EN,
                      g_card.rca << 16) != 0) {
        printf("[emmc] CMD7 failed\n"); return -1;
    }

    /* Read the card's SCR (SD Configuration Register) via ACMD51.
     * This is a card-to-host data transfer of 8 bytes — different from
     * the 512-byte block reads in that the block size is 8 and count
     * is 1.
     *
     * 2026-05-08: Previously we just blindly issued ACMD6 to set 4-bit.
     * bzt's driver reads SCR first to verify the card actually supports
     * 4-bit before switching. If we force 4-bit on a card that doesn't
     * support it, every transfer's CRC fails — which matches the
     * symptoms we've been seeing.
     *
     * SCR bit layout (8 bytes, big-endian on the wire):
     *   byte 0: SCR_STRUCTURE (high nibble) | SD_SPEC (low nibble)
     *   byte 1: DATA_STAT_AFTER_ERASE (1 bit) | SD_SECURITY (3 bits)
     *           | SD_BUS_WIDTHS (4 bits)
     *   ...
     * SD_BUS_WIDTHS bit 2 = 4-bit supported (0x4 in low nibble).
     *
     * Per bzt's encoding the relevant flag in scr[0] is 0x400 (because
     * the controller delivers SCR as 32-bit words; the bus-widths byte
     * lands in bits [10:8] of scr[0]). */
    int sd_supports_4bit = 0;
    EMMC_BLKSIZECNT = (1u << 16) | 8;     /* 1 block of 8 bytes */
    dmb();
    if (emmc_send_acmd(g_card.rca,
                       CMD_INDEX(51) | CMD_RSPNS_48 | CMD_CRCCHK_EN | CMD_IXCHK_EN
                       | CMD_ISDATA | TM_DAT_DIR_CH,
                       0) == 0) {
        /* Wait for read-ready, drain 2 words. */
        int t = 50000;
        int got_ready = 0;
        for (;;) {
            uint32_t ints = EMMC_INTERRUPT;
            if (ints & INT_READ_RDY) {
                EMMC_INTERRUPT = INT_READ_RDY;
                got_ready = 1;
                break;
            }
            if (ints & INT_ALL_ERR) break;
            if (--t <= 0) break;
            udelay(1);
        }
        if (got_ready) {
            uint32_t scr0 = EMMC_DATA;
            uint32_t scr1 = EMMC_DATA;
            (void)scr1;
            /* Check SD_BUS_WIDTHS bit 2 (= 0x400 when packed in scr[0]
             * per bzt's bit layout). */
            if (scr0 & 0x00000400) sd_supports_4bit = 1;
            /* Drain DATA_DONE so the next command sees a clean state. */
            t = 50000;
            for (;;) {
                uint32_t ints = EMMC_INTERRUPT;
                if (ints & INT_DATA_DONE) {
                    EMMC_INTERRUPT = INT_DATA_DONE;
                    break;
                }
                if (--t <= 0) break;
                udelay(1);
            }
            printf("[emmc] SCR scr0=0x%08x %s 4-bit\n",
                   scr0, sd_supports_4bit ? "supports" : "DOES NOT support");
        } else {
            printf("[emmc] SCR read timeout — assuming 1-bit only\n");
        }
    } else {
        printf("[emmc] ACMD51 (SEND_SCR) failed — assuming 1-bit only\n");
    }

    /* ACMD6 SET_BUS_WIDTH 4-bit (arg = 0b10). Only if SCR says yes.
     *
     * 2026-05-08: Match bzt's flags — no CRC check, no index check
     * on this ACMD. Some Arasan controllers reject ACMD6 if those
     * checks are demanded.  */
    if (sd_supports_4bit) {
        if (emmc_send_acmd(g_card.rca,
                           CMD_INDEX(6) | CMD_RSPNS_48,
                           2) == 0) {
            EMMC_CONTROL0 |= C0_HCTL_DWIDTH;
            dmb();
            printf("[emmc] switched to 4-bit data width\n");
        } else {
            printf("[emmc] ACMD6 failed — staying in 1-bit\n");
        }
    } else {
        printf("[emmc] staying in 1-bit (SCR check declined)\n");
    }

    g_card.initialized = 1;
    return 0;
}

/* ─── Block I/O ────────────────────────────────────────────────── */

/* Read a single 512-byte block. `lba` is in 512-byte units for SDHC,
 * in bytes for SDSC (we handle the conversion). */
static int emmc_read_block(uint64_t lba, void* buf) {
    if (!g_card.initialized) return -1;
    uint32_t arg = g_card.is_sdhc ? (uint32_t)lba : (uint32_t)(lba * 512);

    /* Set block size + count: 512 bytes, 1 block */
    EMMC_BLKSIZECNT = (1u << 16) | 512;
    dmb();

    /* CMD17 READ_SINGLE_BLOCK */
    uint32_t cmd = CMD_INDEX(17) | CMD_RSPNS_48 | CMD_CRCCHK_EN | CMD_IXCHK_EN
                 | CMD_ISDATA | TM_DAT_DIR_CH;
    if (emmc_send_cmd(cmd, arg) != 0) return -2;

    /* Wait for read-ready, then drain the FIFO */
    int t = 50000;     /* QEMU-safe: 50ms with udelay(1) on hw */
    for (;;) {
        uint32_t ints = EMMC_INTERRUPT;
        if (ints & INT_READ_RDY) {
            EMMC_INTERRUPT = INT_READ_RDY;
            break;
        }
        if (ints & INT_ALL_ERR) return -3;
        if (--t <= 0) return -4;
        udelay(1);
    }

    /* 128 reads of 4 bytes each = 512 bytes */
    uint32_t* p = (uint32_t*)buf;
    for (int i = 0; i < 128; i++) {
        p[i] = EMMC_DATA;
    }

    /* Wait for data-done */
    t = 50000;     /* QEMU-safe: 50ms with udelay(1) on hw */
    for (;;) {
        uint32_t ints = EMMC_INTERRUPT;
        if (ints & INT_DATA_DONE) {
            EMMC_INTERRUPT = INT_DATA_DONE;
            return 0;
        }
        if (ints & INT_ALL_ERR) return -5;
        if (--t <= 0) return -6;
        udelay(1);
    }
}

/* Read `count` consecutive blocks with one command (CMD18, READ_MULTIPLE_
 * BLOCK; the controller sends CMD12 to stop when the count is reached).
 * One command instead of one per block is what makes large files load
 * quickly. Returns 0, or non-zero on any error (the caller then falls
 * back to single-block reads). */
#define EMMC_MULTI_MAX 128     /* blocks per command (64 KB) */
static int emmc_read_multi(uint64_t lba, uint32_t count, void* buf) {
    if (!g_card.initialized || count == 0 || count > EMMC_MULTI_MAX) return -1;
    uint32_t arg = g_card.is_sdhc ? (uint32_t)lba : (uint32_t)(lba * 512);

    EMMC_BLKSIZECNT = (count << 16) | 512;
    dmb();

    uint32_t cmd = CMD_INDEX(18) | CMD_RSPNS_48 | CMD_CRCCHK_EN | CMD_IXCHK_EN
                 | CMD_ISDATA | TM_DAT_DIR_CH | TM_MULTI_BLOCK | TM_BLKCNT_EN
                 | TM_AUTO_CMD12;
    if (emmc_send_cmd(cmd, arg) != 0) return -2;

    uint32_t* p = (uint32_t*)buf;
    for (uint32_t b = 0; b < count; b++) {
        int t = 50000;
        for (;;) {
            uint32_t ints = EMMC_INTERRUPT;
            if (ints & INT_READ_RDY) { EMMC_INTERRUPT = INT_READ_RDY; break; }
            if (ints & INT_ALL_ERR) return -3;
            if (--t <= 0) return -4;
            udelay(1);
        }
        for (int i = 0; i < 128; i++) *p++ = EMMC_DATA;
    }

    int t = 50000;
    for (;;) {
        uint32_t ints = EMMC_INTERRUPT;
        if (ints & INT_DATA_DONE) { EMMC_INTERRUPT = INT_DATA_DONE; return 0; }
        if (ints & INT_ALL_ERR) return -5;
        if (--t <= 0) return -6;
        udelay(1);
    }
}

/* Write a single 512-byte block. Same semantics as read. */
static int emmc_write_block(uint64_t lba, const void* buf) {
    if (!g_card.initialized) return -1;
    uint32_t arg = g_card.is_sdhc ? (uint32_t)lba : (uint32_t)(lba * 512);

    EMMC_BLKSIZECNT = (1u << 16) | 512;
    dmb();

    uint32_t cmd = CMD_INDEX(24) | CMD_RSPNS_48 | CMD_CRCCHK_EN | CMD_IXCHK_EN
                 | CMD_ISDATA | TM_DAT_DIR_HC;
    if (emmc_send_cmd(cmd, arg) != 0) return -2;

    /* Wait for write-ready */
    int t = 50000;     /* QEMU-safe: 50ms with udelay(1) on hw */
    for (;;) {
        uint32_t ints = EMMC_INTERRUPT;
        if (ints & INT_WRITE_RDY) {
            EMMC_INTERRUPT = INT_WRITE_RDY;
            break;
        }
        if (ints & INT_ALL_ERR) return -3;
        if (--t <= 0) return -4;
        udelay(1);
    }

    const uint32_t* p = (const uint32_t*)buf;
    for (int i = 0; i < 128; i++) {
        EMMC_DATA = p[i];
    }

    t = 50000;     /* QEMU-safe: 50ms with udelay(1) on hw */
    for (;;) {
        uint32_t ints = EMMC_INTERRUPT;
        if (ints & INT_DATA_DONE) {
            EMMC_INTERRUPT = INT_DATA_DONE;
            return 0;
        }
        if (ints & INT_ALL_ERR) return -5;
        if (--t <= 0) return -6;
        udelay(1);
    }
}

/* ─── pi_block_dev vtable ──────────────────────────────────────── */

static int g_multi_ok = 1;      /* cleared if the card refuses CMD18 */

static int emmc_block_read(void* ctx, uint64_t lba, uint32_t count, void* buf) {
    (void)ctx;
    uint8_t* p = (uint8_t*)buf;
    /* Several blocks: one multi-block command per 64 KB. If the card or
     * controller ever refuses, fall back to single blocks for good. */
    while (count > 1 && g_multi_ok) {
        uint32_t n = count < EMMC_MULTI_MAX ? count : EMMC_MULTI_MAX;
        if (emmc_read_multi(lba, n, p) != 0) {
            g_multi_ok = 0;
            printf("[emmc] multi-block read refused; reading one block at a time\n");
            break;
        }
        lba += n; p += (size_t)n * PI_BLOCK_SIZE; count -= n;
    }
    for (uint32_t i = 0; i < count; i++) {
        int rc = emmc_read_block(lba + i, p + i * PI_BLOCK_SIZE);
        if (rc != 0) return rc;
    }
    return 0;
}

static int emmc_block_write(void* ctx, uint64_t lba, uint32_t count, const void* buf) {
    (void)ctx;
    const uint8_t* p = (const uint8_t*)buf;
    for (uint32_t i = 0; i < count; i++) {
        int rc = emmc_write_block(lba + i, p + i * PI_BLOCK_SIZE);
        if (rc != 0) return rc;
    }
    return 0;
}

/* Public entry point. Brings up the card and fills in the vtable.
 * Returns 0 on success, -1 if no card / init failure. */
int pi_block_init_emmc(pi_block_dev* out) {
    if (!out) return -1;
    if (emmc_card_init() != 0) return -1;
    out->read         = emmc_block_read;
    out->write        = emmc_block_write;
    out->ctx          = NULL;
    out->total_blocks = g_card.total_blocks;
    return 0;
}
