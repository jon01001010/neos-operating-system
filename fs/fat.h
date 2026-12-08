/* fat.h — small FAT16/FAT32 reader and writer.
 *
 * Just enough to keep NEos modules as ordinary .nb files on the card's
 * boot partition: list a directory, read a file, and replace a file's
 * contents (creating the file, and a first-level directory, if needed),
 * and delete a file (NEos empties the UPDATE folder so).
 *
 * Names are 8.3 ("TERMINAL.NB"). Long-name entries written by other
 * systems are skipped; each file is reached through its short alias,
 * which is all NEos needs because a module's name is in its own header.
 * Directories are the root ("") or one directory inside it.
 */
#ifndef NEOS_FAT_H
#define NEOS_FAT_H

#include <stdint.h>
#include "pi_block.h"

typedef struct {
    pi_block_dev* dev;
    int      bits;          /* 16 or 32 */
    uint32_t part_lba;      /* first sector of the volume */
    uint32_t spc;           /* sectors per cluster */
    uint32_t fat_lba;       /* first FAT */
    uint32_t fat_sectors;   /* sectors per FAT */
    uint32_t n_fats;
    uint32_t root_lba;      /* FAT16: fixed root directory */
    uint32_t root_sectors;
    uint32_t root_cluster;  /* FAT32: root directory chain */
    uint32_t data_lba;      /* sector of cluster 2 */
    uint32_t n_clusters;
    uint32_t fsinfo_lba;    /* FAT32, 0 if none */
    uint32_t free_hint;     /* where to start looking for a free cluster */
    uint32_t sectors_written; /* sectors really written since mount */
    uint32_t sectors_same;    /* sectors left alone because they had not changed */
    int      fsinfo_delta;    /* free-cluster count change not yet written to FSInfo */
} fat_fs;

/* Find and mount the FAT volume on a disk: the first FAT partition in
 * the partition table (FAT-typed entries first, then any entry holding
 * a FAT volume, then a GPT's partitions), or the whole disk if it has no
 * table. */
int fat_mount(fat_fs* fs, pi_block_dev* dev);

/* Why a disk does or does not mount, in a few words for the person
 * (the watch's TF card): 0 and "FAT32, N MB" when it mounts; else -1 and
 * the reason: not formatted, exFAT or NTFS ("format it FAT32"), GPT
 * with no FAT partition, the partition types found, ... */
int fat_why(pi_block_dev* dev, char* out, int max);

/* Call cb for every file in a directory. name is "NAME.EXT". Returning
 * non-zero from cb stops the listing. Returns -1 if dir does not exist. */
typedef int (*fat_list_cb)(void* user, const char* name, uint32_t size);
int fat_list(fat_fs* fs, const char* dir, fat_list_cb cb, void* user);

/* The same, folders too (is_dir 1; "." and ".." left out): what the SD
 * inspector shows. */
typedef int (*fat_list_all_cb)(void* user, const char* name, uint32_t size, int is_dir);
int fat_list_all(fat_fs* fs, const char* dir, fat_list_all_cb cb, void* user);

/* Read a whole file. Returns 0 and sets *len, -1 if missing, -2 if it
 * does not fit in max bytes. */
int fat_read(fat_fs* fs, const char* dir, const char* name,
             uint8_t* buf, uint32_t max, uint32_t* len);

/* Read n bytes from byte off of a file into buf (*got: how many; fewer
 * at its end). *size, if not NULL, gets the file's size. Walks and reads
 * only what the range needs. 0, or -1 if missing or unreadable. */
int fat_read_at(fat_fs* fs, const char* dir, const char* name, uint32_t off,
                uint8_t* buf, uint32_t n, uint32_t* got, uint32_t* size);

/* Replace a file's contents, creating the file and the directory if they
 * do not exist. Returns 0 on success. */
int fat_write(fat_fs* fs, const char* dir, const char* name,
              const uint8_t* data, uint32_t len);

/* Add bytes to the end of a file, creating the file (and the directory)
 * if it does not exist. A large file can so be written a piece at a
 * time, never whole in memory. Returns 0 on success. */
int fat_append(fat_fs* fs, const char* dir, const char* name,
               const uint8_t* data, uint32_t len);

/* Overwrite n bytes from byte off, inside the file's present size (it
 * never grows here); sectors that do not change are not written. A large
 * file's small parts (a module's footer beside its picture) are changed
 * so without the whole file in memory. 0, or -1. */
int fat_write_at(fat_fs* fs, const char* dir, const char* name, uint32_t off,
                 const uint8_t* data, uint32_t n);

/* Delete a file: free its clusters and mark its directory entry, and the
 * long-name entries in front of it, deleted. Returns 0 on success, -1 if
 * it does not exist (or is a directory) or the card refused a write. */
int fat_delete(fat_fs* fs, const char* dir, const char* name);

/* 1 if the file exists. */
int fat_exists(fat_fs* fs, const char* dir, const char* name);

#endif
