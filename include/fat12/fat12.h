/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * A small FAT12 file system: files and directories with 8.3 names on any
 * 512-byte block device.
 *
 *   fat12_volume_t volume;
 *   fat12_file_t file;
 *   uint32_t written;
 *
 *   fat12_mount(&volume, &device);
 *   fat12_open(&volume, &file, "/LOGS/BOOT.TXT", FAT12_WRITE | FAT12_CREATE | FAT12_APPEND);
 *   fat12_write(&file, "hello\n", 6, &written);
 *   fat12_close(&file);
 *   fat12_unmount(&volume);
 *
 * Names are 8.3: up to eight characters, a dot, up to three, in letters,
 * digits and ! # $ % & ' ( ) - @ ^ _ ` { } ~. Lower case is accepted and
 * stored upper case; matching ignores case. Paths separate with / (or \),
 * with or without a leading one. Files a host gave long names are reached
 * by their short alias (README~1.TXT); their long-name entries are skipped
 * in listings and removed with the file.
 *
 * Memory: the volume holds one 512-byte block buffer, shared by every
 * open file and directory. Nothing is allocated. Not thread-safe: use a
 * volume from one thread at a time.
 */

#ifndef FAT12_H
#define FAT12_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FAT12_BLOCK_SIZE        512u
#define FAT12_NAME_SIZE         13u     /* "FILENAME.EXT" and its NUL */
#define FAT12_LABEL_SIZE        12u     /* volume label and its NUL */

typedef enum {
    FAT12_OK = 0,
    FAT12_END,                  /* fat12_readdir(): no more entries */
    FAT12_NOT_FOUND,
    FAT12_EXISTS,
    FAT12_NOT_A_DIRECTORY,
    FAT12_IS_A_DIRECTORY,
    FAT12_NOT_EMPTY,            /* fat12_rmdir() of a directory with entries */
    FAT12_DISK_FULL,
    FAT12_DIRECTORY_FULL,       /* the root directory's fixed table is full */
    FAT12_BAD_NAME,             /* not a valid 8.3 name */
    FAT12_DENIED,               /* read-only file, or not opened for this */
    FAT12_INVALID,              /* not mounted or open, seek past the end, ... */
    FAT12_IO_ERROR,             /* the block device failed */
    FAT12_NOT_FAT12,            /* fat12_mount(): no FAT12 file system found */
    FAT12_CORRUPT,              /* a cluster chain leaves the disk or loops */
} fat12_result_t;

/* The block device: 512-byte blocks numbered from 0. sync() may be NULL.
 * block_count is the device's size; fat12_mount() refuses a file system
 * larger than it. 0 means unknown, and the size is not checked. */
typedef struct {
    bool (*read)(void *context, uint32_t lba, uint8_t *buf);
    bool (*write)(void *context, uint32_t lba, const uint8_t *data);
    bool (*sync)(void *context);
    void *context;
    uint32_t block_count;
} fat12_device_t;

/* Open flags */
#define FAT12_READ              0x01u
#define FAT12_WRITE             0x02u
#define FAT12_CREATE            0x04u   /* create if missing (needs FAT12_WRITE) */
#define FAT12_TRUNCATE          0x08u   /* empty an existing file (needs FAT12_WRITE) */
#define FAT12_APPEND            0x10u   /* every write goes to the end */

/* Attributes */
#define FAT12_ATTR_READ_ONLY    0x01u
#define FAT12_ATTR_HIDDEN       0x02u
#define FAT12_ATTR_SYSTEM       0x04u
#define FAT12_ATTR_DIRECTORY    0x10u
#define FAT12_ATTR_ARCHIVE      0x20u

/* A FAT timestamp: date in the high half, time in the low; see
 * fat12_timestamp() */
typedef uint32_t fat12_time_t;

/* Gives the time for new and written entries; NULL means 1 January 1980 */
typedef fat12_time_t (*fat12_clock_t)(void);

typedef struct {
    char name[FAT12_NAME_SIZE];         /* "NAME.EXT", upper case */
    uint32_t size;                      /* 0 for a directory */
    uint8_t attributes;
    bool directory;
    fat12_time_t modified;
} fat12_info_t;

/* Private: do not access the members directly */
typedef struct {
    fat12_device_t device;
    fat12_clock_t clock;
    bool mounted;
    uint8_t blocks_per_cluster;
    uint8_t fat_count;
    uint16_t fat_blocks;
    uint16_t root_entries;
    uint16_t cluster_count;             /* data clusters, numbered 2 upwards */
    uint16_t next_free;                 /* where the next allocation looks first */
    uint32_t block_count;
    uint32_t fat_lba;
    uint32_t root_lba;
    uint32_t data_lba;
    uint32_t window_lba;                /* block in window[]; FAT12_NO_BLOCK if none */
    bool window_dirty;
    uint8_t window[FAT12_BLOCK_SIZE];
} fat12_volume_t;

typedef struct {
    fat12_volume_t *volume;
    uint32_t entry_lba;                 /* where the directory entry is */
    uint16_t entry_offset;
    uint16_t first_cluster;             /* 0 for an empty file */
    uint32_t size;
    uint32_t position;
    uint16_t cluster;                   /* holding position, once found; 0 before */
    uint16_t cluster_index;             /* its place in the chain */
    uint8_t flags;                      /* open flags */
    bool open;
    bool entry_dirty;
} fat12_file_t;

typedef struct {
    fat12_volume_t *volume;
    uint16_t first_cluster;             /* 0 for the root directory */
    uint16_t cluster;                   /* holding entry index, subdirectories */
    uint32_t cluster_base;              /* index of that cluster's first entry */
    uint32_t index;                     /* next entry to look at */
} fat12_dir_t;

/* Mount the volume on the device: reads and checks block 0. clock may be
 * NULL. */
fat12_result_t fat12_mount(fat12_volume_t *volume, const fat12_device_t *device, fat12_clock_t clock);

/* Write everything back. Close the files first: an open file's size and
 * clusters reach its directory entry only on fat12_close() or
 * fat12_file_sync(). */
fat12_result_t fat12_unmount(fat12_volume_t *volume);

/* Write back what is held without unmounting */
fat12_result_t fat12_sync(fat12_volume_t *volume);

fat12_result_t fat12_open(fat12_volume_t *volume, fat12_file_t *file, const char *path, uint8_t flags);
fat12_result_t fat12_read(fat12_file_t *file, void *buf, uint32_t len, uint32_t *read);
fat12_result_t fat12_write(fat12_file_t *file, const void *data, uint32_t len, uint32_t *written);

/* Move to offset, 0 to the file's size */
fat12_result_t fat12_seek(fat12_file_t *file, uint32_t offset);

/* Cut the file at its position: what follows is freed. Needs FAT12_WRITE. */
fat12_result_t fat12_truncate(fat12_file_t *file);

uint32_t fat12_tell(const fat12_file_t *file);
uint32_t fat12_size(const fat12_file_t *file);

/* Update the directory entry (size, clusters, time) and write back */
fat12_result_t fat12_file_sync(fat12_file_t *file);
fat12_result_t fat12_close(fat12_file_t *file);

/* Files only; a file that is open must not be removed */
fat12_result_t fat12_remove(fat12_volume_t *volume, const char *path);

/* A file may move to another directory; a directory may only be renamed
 * where it is */
fat12_result_t fat12_rename(fat12_volume_t *volume, const char *from, const char *to);

fat12_result_t fat12_mkdir(fat12_volume_t *volume, const char *path);
fat12_result_t fat12_rmdir(fat12_volume_t *volume, const char *path);

/* "/" (or "") is the root directory */
fat12_result_t fat12_stat(fat12_volume_t *volume, const char *path, fat12_info_t *info);

/* List a directory: fat12_readdir() gives FAT12_OK per entry, then
 * FAT12_END. "." and "..", volume labels and long-name entries are
 * skipped. */
fat12_result_t fat12_opendir(fat12_volume_t *volume, fat12_dir_t *dir, const char *path);
fat12_result_t fat12_readdir(fat12_dir_t *dir, fat12_info_t *info);

fat12_result_t fat12_free_bytes(fat12_volume_t *volume, uint32_t *bytes);

/* The volume label, without trailing spaces ("" if none), and the serial
 * number (0 if none). The label comes from the root directory, or else
 * the boot block, as DOS does it. */
fat12_result_t fat12_volume_label(fat12_volume_t *volume, char label[FAT12_LABEL_SIZE], uint32_t *serial);

fat12_time_t fat12_timestamp(unsigned year, unsigned month, unsigned day, unsigned hour, unsigned minute,
                             unsigned second);

const char *fat12_result_string(fat12_result_t result);

#ifdef __cplusplus
}
#endif

#endif /* FAT12_H */
