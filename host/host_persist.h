/* host_persist.h — native host-function module for key/value persistence.
 *
 * Exposes the 4 functions from the live host's extern table:
 *
 *   host_persist_save(key_addr, data_addr)   — save data under key
 *   host_persist_load(key_addr) -> i32        — load data, returns
 *                                               scratch address (0 if miss)
 *   host_persist_list() -> i32                — list keys, returns
 *                                               scratch address (0 if none)
 *   host_persist_delete(key_addr)             — remove a key
 *
 * Arguments that are "_addr" are offsets into the *persist NB module's*
 * linear memory. The driver reads key/data via a memory-read callback,
 * writes results via a memory-write callback.
 *
 * Result-passing convention (our design — the browser version is half-
 * implemented, so we get to define this cleanly):
 *   - `load` writes [len:i32][bytes...] to scratch_addr and returns that
 *     address. Caller reads length, then bytes. Returns 0 if key not found.
 *   - `list` writes [count:i32][key0\0key1\0...keyN\0] to scratch_addr.
 *
 * Default scratch_addr is 8192 (well clear of typical module data).
 * Configurable via host_persist_config.
 *
 * Backends:
 *
 *   HOST_PERSIST_BACKEND_MEMORY (default)
 *     In-process hash table. Fast, non-persistent, test-friendly.
 *
 *   HOST_PERSIST_BACKEND_FILE
 *     Append-only log file with periodic compaction. Survives restarts.
 *     Uses cfg.path as the file location. No external deps.
 *
 *   HOST_PERSIST_BACKEND_NULL
 *     Silently discards saves, never loads, never lists.
 */
#ifndef HOST_PERSIST_H
#define HOST_PERSIST_H

#include "kernel.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    HOST_PERSIST_BACKEND_MEMORY = 0,
    HOST_PERSIST_BACKEND_FILE   = 1,
    HOST_PERSIST_BACKEND_NULL   = 2,
    HOST_PERSIST_BACKEND_BLOCK  = 3,   /* append-only log on a block device */
} host_persist_backend;

/* Callbacks for reading/writing the persist NB module's linear memory. */
typedef int (*host_persist_mem_read) (void* user, uint32_t addr,
                                      uint8_t* buf, size_t max_len,
                                      size_t* out_len);
/* Reads up to max_len bytes starting at addr; stops at first NUL for
 * string contexts. out_len is bytes copied excluding any NUL.
 * Returns 0 on success, nonzero on OOB or other error. */

typedef int (*host_persist_mem_write)(void* user, uint32_t addr,
                                      const uint8_t* buf, size_t len);
/* Writes `len` bytes starting at addr. Returns 0 on success. */

/* Block-device callbacks for the BLOCK backend. The caller wires these
 * to whatever block driver they have (pi_block_dev's read/write in the
 * kernel; could be a ramdisk in tests). LBAs are 512-byte sectors.
 * Both return 0 on success, non-zero on error. */
typedef int (*host_persist_block_read) (void* ctx, uint64_t lba,
                                        uint32_t count, void* buf);
typedef int (*host_persist_block_write)(void* ctx, uint64_t lba,
                                        uint32_t count, const void* buf);

typedef struct {
    host_persist_backend backend;

    /* Memory bridge — required. */
    host_persist_mem_read  mem_read;
    host_persist_mem_write mem_write;
    void*                  mem_user;

    /* File backend: path to the log file. Required if backend==FILE. */
    const char* path;

    /* BLOCK backend: required if backend==BLOCK. */
    host_persist_block_read  block_read;
    host_persist_block_write block_write;
    void*                    block_ctx;
    uint64_t                 block_start_lba;  /* first LBA of the log */
    uint64_t                 block_lba_count;  /* total LBAs available */

    /* Address in module memory where load/list results are written.
     * Default: 8192. */
    uint32_t    scratch_addr;

    /* Size limits (applied at save time). Defaults match the live host:
     * key=256, data=4096. */
    uint32_t    max_key_bytes;
    uint32_t    max_data_bytes;
} host_persist_config;

int host_persist_backend_available(host_persist_backend b);
const char* host_persist_backend_name(host_persist_backend b);

/* Register the host_persist driver with a kernel under module_name
 * (typically "host_persist"). Registers MODULE_DRIVER_INPROC + four
 * functions + marks READY. */
int  host_persist_register(kernel_t* k, const char* module_name,
                           const host_persist_config* cfg);

int  host_persist_reconfigure(const char* module_name,
                              const host_persist_config* cfg);

void host_persist_shutdown(kernel_t* k, const char* module_name);

/* Entry count (memory backend) or recorded entry count (file backend). */
int  host_persist_count(const char* module_name);

/* Direct put for native callers — seeds an entry as if it had come in
 * via host_persist_save from an NB module. Useful for boot-time seed
 * data and for the memdump UI module's verification. */
int  host_persist_put_string(const char* module_name,
                             const char* key, const char* value);

/* Direct delete for native callers — mirror of put_string. Records the
 * removal in the activity ring. No error if key doesn't exist. */
int  host_persist_delete_string(const char* module_name, const char* key);

/* Direct read and enumeration for native callers. */
int  host_persist_get_string(const char* module_name, const char* key,
                             char* out, size_t max);
int  host_persist_key_at(const char* module_name, int idx, char* out, size_t max);


#ifdef __cplusplus
}
#endif
#endif
