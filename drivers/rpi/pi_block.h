// pi_block.h — abstract block-device interface for SD-card storage.
//
// pi_emmc.c drives the SD card; pi_block.c provides a RAM-backed disk
// and finds the region of a card that NEos may write to.
#ifndef PI_BLOCK_H
#define PI_BLOCK_H

#include <stdint.h>
#include <stddef.h>

#define PI_BLOCK_SIZE 512

/* Block driver vtable. read/write return 0 on success, non-zero on error. */
typedef struct {
    int (*read) (void* ctx, uint64_t lba, uint32_t count, void* buf);
    int (*write)(void* ctx, uint64_t lba, uint32_t count, const void* buf);
    void* ctx;
    uint64_t total_blocks;
} pi_block_dev;

/* Initialize a 16 MiB RAM-backed disk. Useful as a stand-in until the
 * EMMC driver is written, and for QEMU runs that don't model EMMC. */
int pi_block_init_ram(pi_block_dev* out, void* backing, size_t backing_size);

/* Bring up the EMMC controller and the SD card (pi_emmc.c). */
int pi_block_init_emmc(pi_block_dev* out);

/* Bring up the SD card through the SDHOST controller (pi_sdhost.c). */
int pi_block_init_sdhost(pi_block_dev* out);

/* SDHOST's clocks after pi_block_init_sdhost: the core clock it runs
 * from, whether the firmware sets its divider, and the card's clock. */
void pi_sdhost_clock_info(uint32_t* core_hz, int* fw_divider, uint32_t* sd_hz);

/* Find the SD card: power the slot, then try each controller until one
 * reads a boot sector. `via` is set to the controller's name. */
int pi_block_init_card(pi_block_dev* out, const char** via);
extern char pi_block_why[96];   /* each controller's answer, in words */

#endif
