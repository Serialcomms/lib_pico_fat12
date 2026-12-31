/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

/** \file fat12.h
 *  \defgroup pico_fat12 pico_fat12
 *
 * \brief A small FAT12 file system: files and directories with 8.3 names on any 512-byte block device
 *
 * \code
 *   fat12_volume_t volume;
 *   fat12_file_t file;
 *   uint32_t written;
 *
 *   fat12_mount(&volume, &device, NULL);
 *   fat12_open(&volume, &file, "/LOGS/BOOT.TXT", FAT12_WRITE | FAT12_CREATE | FAT12_APPEND);
 *   fat12_write(&file, "hello\n", 6, &written);
 *   fat12_close(&file);
 *   fat12_unmount(&volume);
 * \endcode
 *
 * Names are 8.3: up to eight characters, a dot, up to three, in letters,
 * digits and ! # $ % & ' ( ) - @ ^ _ ` { } ~. Lower case is accepted and
 * stored upper case; matching ignores case. Paths separate with / (or \\),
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

#define FAT12_BLOCK_SIZE        512u    /*!< Bytes in a block of the device */
#define FAT12_NAME_SIZE         13u     /*!< "FILENAME.EXT" and its NUL */
#define FAT12_LABEL_SIZE        12u     /*!< Volume label and its NUL */

/*! \brief What a call of the library came to
 *  \ingroup pico_fat12
 *
 * fat12_result_string() gives the text.
 */
typedef enum {
    FAT12_OK = 0,
    FAT12_END,                  /*!< fat12_readdir(): no more entries */
    FAT12_NOT_FOUND,
    FAT12_EXISTS,
    FAT12_NOT_A_DIRECTORY,
    FAT12_IS_A_DIRECTORY,
    FAT12_NOT_EMPTY,            /*!< fat12_rmdir() of a directory with entries */
    FAT12_DISK_FULL,
    FAT12_DIRECTORY_FULL,       /*!< The root directory's fixed table is full */
    FAT12_BAD_NAME,             /*!< Not a valid 8.3 name */
    FAT12_DENIED,               /*!< Read-only file, or not opened for this */
    FAT12_INVALID,              /*!< Not mounted or open, seek past the end, ... */
    FAT12_IO_ERROR,             /*!< The block device failed */
    FAT12_NOT_FAT12,            /*!< fat12_mount(): no FAT12 file system found */
    FAT12_CORRUPT,              /*!< A cluster chain leaves the disk or loops */
} fat12_result_t;

/*! \brief The block device: 512-byte blocks numbered from 0
 *  \ingroup pico_fat12
 */
typedef struct {
    bool (*read)(void *context, uint32_t lba, uint8_t *buf);            /*!< Read block lba; false on failure */
    bool (*write)(void *context, uint32_t lba, const uint8_t *data);    /*!< Write block lba; false on failure */
    bool (*sync)(void *context);        /*!< Make written blocks durable; may be NULL */
    void *context;                      /*!< Passed to the three functions */
    /*! The device's size in blocks. fat12_mount() refuses a file system larger than it. 0 means unknown, and
     *  the size is not checked. */
    uint32_t block_count;
} fat12_device_t;

/* Open flags */
#define FAT12_READ              0x01u   /*!< Open for reading */
#define FAT12_WRITE             0x02u   /*!< Open for writing */
#define FAT12_CREATE            0x04u   /*!< Create if missing (needs FAT12_WRITE) */
#define FAT12_TRUNCATE          0x08u   /*!< Empty an existing file (needs FAT12_WRITE) */
#define FAT12_APPEND            0x10u   /*!< Every write goes to the end */

/* Attributes */
#define FAT12_ATTR_READ_ONLY    0x01u   /*!< Not opened for writing, not removed */
#define FAT12_ATTR_HIDDEN       0x02u
#define FAT12_ATTR_SYSTEM       0x04u
#define FAT12_ATTR_DIRECTORY    0x10u
#define FAT12_ATTR_ARCHIVE      0x20u   /*!< Set on every new and written file */

/*! \brief A FAT timestamp: date in the high half, time in the low
 *  \ingroup pico_fat12
 *
 * \sa fat12_timestamp()
 */
typedef uint32_t fat12_time_t;

/*! \brief Gives the time for new and written entries
 *  \ingroup pico_fat12
 *
 * Given to fat12_mount(). NULL there means 1 January 1980.
 */
typedef fat12_time_t (*fat12_clock_t)(void);

/*! \brief A directory entry, from fat12_stat() and fat12_readdir()
 *  \ingroup pico_fat12
 */
typedef struct {
    char name[FAT12_NAME_SIZE];         /*!< "NAME.EXT", upper case */
    uint32_t size;                      /*!< 0 for a directory */
    uint8_t attributes;                 /*!< FAT12_ATTR_ bits */
    bool directory;
    fat12_time_t modified;
} fat12_info_t;

/*! \brief A mounted volume
 *  \ingroup pico_fat12
 *
 * Private: do not access the members directly.
 */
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

/*! \brief An open file
 *  \ingroup pico_fat12
 *
 * Private: do not access the members directly.
 */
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

/*! \brief A directory being listed
 *  \ingroup pico_fat12
 *
 * Private: do not access the members directly.
 */
typedef struct {
    fat12_volume_t *volume;
    uint16_t first_cluster;             /* 0 for the root directory */
    uint16_t cluster;                   /* holding entry index, subdirectories */
    uint32_t cluster_base;              /* index of that cluster's first entry */
    uint32_t index;                     /* next entry to look at */
} fat12_dir_t;

/*! \brief Mount the volume on the device
 *  \ingroup pico_fat12
 *
 * Reads and checks block 0.
 *
 * \param volume The volume to fill in
 * \param device The block device; copied
 * \param clock Gives the time for new and written entries; may be NULL
 * \return FAT12_OK, FAT12_NOT_FAT12 for no FAT12 file system or one larger than the device, or FAT12_IO_ERROR
 */
fat12_result_t fat12_mount(fat12_volume_t *volume, const fat12_device_t *device, fat12_clock_t clock);

/*! \brief Write everything back and unmount
 *  \ingroup pico_fat12
 *
 * Close the files first: an open file's size and clusters reach its directory entry only on fat12_close() or
 * fat12_file_sync().
 *
 * \param volume A mounted volume
 * \return FAT12_OK, FAT12_INVALID if not mounted, or FAT12_IO_ERROR
 */
fat12_result_t fat12_unmount(fat12_volume_t *volume);

/*! \brief Write back what is held without unmounting
 *  \ingroup pico_fat12
 *
 * \param volume A mounted volume
 * \return FAT12_OK, FAT12_INVALID if not mounted, or FAT12_IO_ERROR
 */
fat12_result_t fat12_sync(fat12_volume_t *volume);

/*! \brief Open a file
 *  \ingroup pico_fat12
 *
 * The position starts at 0, or at the end with FAT12_APPEND.
 *
 * \param volume A mounted volume
 * \param file The handle to fill in
 * \param path The file's path
 * \param flags FAT12_READ, FAT12_WRITE or both, with FAT12_CREATE, FAT12_TRUNCATE and FAT12_APPEND
 * \return FAT12_OK, FAT12_NOT_FOUND, FAT12_IS_A_DIRECTORY, FAT12_DENIED for writing a read-only file,
 *         FAT12_INVALID for flags that do not go together, FAT12_BAD_NAME, FAT12_DIRECTORY_FULL or FAT12_DISK_FULL
 *         when creating, or a device or chain error
 */
fat12_result_t fat12_open(fat12_volume_t *volume, fat12_file_t *file, const char *path, uint8_t flags);

/*! \brief Read from the position, which moves on
 *  \ingroup pico_fat12
 *
 * \param file A file open with FAT12_READ
 * \param buf Where the bytes go
 * \param len The most to read
 * \param read Set to the bytes read: fewer than len at the end of the file. Must not be NULL.
 * \return FAT12_OK, FAT12_DENIED if not open for reading, FAT12_INVALID if not open, or a device or chain error
 */
fat12_result_t fat12_read(fat12_file_t *file, void *buf, uint32_t len, uint32_t *read);

/*! \brief Write at the position, which moves on; with FAT12_APPEND, at the end
 *  \ingroup pico_fat12
 *
 * \param file A file open with FAT12_WRITE
 * \param data The bytes to write
 * \param len How many
 * \param written Set to the bytes written: fewer than len if the disk filled. Must not be NULL.
 * \return FAT12_OK, FAT12_DISK_FULL, FAT12_DENIED if not open for writing, FAT12_INVALID if not open, or a
 *         device or chain error
 */
fat12_result_t fat12_write(fat12_file_t *file, const void *data, uint32_t len, uint32_t *written);

/*! \brief Move the position
 *  \ingroup pico_fat12
 *
 * \param file An open file
 * \param offset 0 to the file's size
 * \return FAT12_OK, or FAT12_INVALID if not open or offset is past the end
 */
fat12_result_t fat12_seek(fat12_file_t *file, uint32_t offset);

/*! \brief Cut the file at its position: what follows is freed
 *  \ingroup pico_fat12
 *
 * \param file A file open with FAT12_WRITE
 * \return FAT12_OK, FAT12_DENIED if not open for writing, FAT12_INVALID if not open, or a device or chain error
 */
fat12_result_t fat12_truncate(fat12_file_t *file);

/*! \brief The position of an open file
 *  \ingroup pico_fat12
 *
 * \param file An open file
 * \return The offset of the next read or write
 */
uint32_t fat12_tell(const fat12_file_t *file);

/*! \brief The size of an open file
 *  \ingroup pico_fat12
 *
 * \param file An open file
 * \return Its size in bytes, with what has been written through this handle
 */
uint32_t fat12_size(const fat12_file_t *file);

/*! \brief Update the directory entry (size, clusters, time) and write back
 *  \ingroup pico_fat12
 *
 * \param file An open file
 * \return FAT12_OK, FAT12_INVALID if not open, or FAT12_IO_ERROR
 */
fat12_result_t fat12_file_sync(fat12_file_t *file);

/*! \brief Close a file, as fat12_file_sync() first
 *  \ingroup pico_fat12
 *
 * \param file An open file; closed whatever the result
 * \return FAT12_OK, FAT12_INVALID if not open, or FAT12_IO_ERROR
 */
fat12_result_t fat12_close(fat12_file_t *file);

/*! \brief Remove a file
 *  \ingroup pico_fat12
 *
 * A file that is open must not be removed.
 *
 * \param volume A mounted volume
 * \param path The file's path
 * \return FAT12_OK, FAT12_NOT_FOUND, FAT12_IS_A_DIRECTORY, FAT12_DENIED for a read-only file, or a device or
 *         chain error
 */
fat12_result_t fat12_remove(fat12_volume_t *volume, const char *path);

/*! \brief Rename a file or directory
 *  \ingroup pico_fat12
 *
 * A file may move to another directory. A directory may only be renamed where it is.
 *
 * \param volume A mounted volume
 * \param from The path now
 * \param to The new path, which must not exist
 * \return FAT12_OK, FAT12_NOT_FOUND, FAT12_EXISTS, FAT12_BAD_NAME, FAT12_INVALID for moving a directory,
 *         FAT12_DIRECTORY_FULL or FAT12_DISK_FULL when moving, or a device or chain error
 */
fat12_result_t fat12_rename(fat12_volume_t *volume, const char *from, const char *to);

/*! \brief Make a directory
 *  \ingroup pico_fat12
 *
 * \param volume A mounted volume
 * \param path The new directory; its parent must exist
 * \return FAT12_OK, FAT12_EXISTS, FAT12_NOT_FOUND, FAT12_BAD_NAME, FAT12_DIRECTORY_FULL, FAT12_DISK_FULL, or a
 *         device or chain error
 */
fat12_result_t fat12_mkdir(fat12_volume_t *volume, const char *path);

/*! \brief Remove an empty directory
 *  \ingroup pico_fat12
 *
 * \param volume A mounted volume
 * \param path The directory
 * \return FAT12_OK, FAT12_NOT_FOUND, FAT12_NOT_A_DIRECTORY, FAT12_NOT_EMPTY, FAT12_INVALID for the root, or a
 *         device or chain error
 */
fat12_result_t fat12_rmdir(fat12_volume_t *volume, const char *path);

/*! \brief Look up a path
 *  \ingroup pico_fat12
 *
 * \param volume A mounted volume
 * \param path A file or directory; "/" (or "") is the root directory
 * \param info Filled in. For the root: name "/", directory set, the rest 0.
 * \return FAT12_OK, FAT12_NOT_FOUND, FAT12_INVALID if not mounted, or a device or chain error
 */
fat12_result_t fat12_stat(fat12_volume_t *volume, const char *path, fat12_info_t *info);

/*! \brief Start listing a directory
 *  \ingroup pico_fat12
 *
 * \param volume A mounted volume
 * \param dir The handle to fill in; there is nothing to close
 * \param path The directory; "/" (or "") is the root directory
 * \return FAT12_OK, FAT12_NOT_FOUND, FAT12_NOT_A_DIRECTORY, FAT12_INVALID if not mounted, or a device or chain
 *         error
 */
fat12_result_t fat12_opendir(fat12_volume_t *volume, fat12_dir_t *dir, const char *path);

/*! \brief The next entry of a directory
 *  \ingroup pico_fat12
 *
 * ".", "..", volume labels and long-name entries are skipped.
 *
 * \param dir From fat12_opendir()
 * \param info Filled in
 * \return FAT12_OK per entry, then FAT12_END; or a device or chain error
 */
fat12_result_t fat12_readdir(fat12_dir_t *dir, fat12_info_t *info);

/*! \brief Free space on the volume
 *  \ingroup pico_fat12
 *
 * Reads the whole FAT.
 *
 * \param volume A mounted volume
 * \param bytes Set to the free clusters, in bytes
 * \return FAT12_OK, FAT12_INVALID if not mounted, or FAT12_IO_ERROR
 */
fat12_result_t fat12_free_bytes(fat12_volume_t *volume, uint32_t *bytes);

/*! \brief The volume label and serial number
 *  \ingroup pico_fat12
 *
 * The label comes from the root directory, or else the boot block, as DOS does it.
 *
 * \param volume A mounted volume
 * \param label Set to the label without trailing spaces, "" if none
 * \param serial Set to the serial number, 0 if none
 * \return FAT12_OK, FAT12_INVALID if not mounted, or FAT12_IO_ERROR
 */
fat12_result_t fat12_volume_label(fat12_volume_t *volume, char label[FAT12_LABEL_SIZE], uint32_t *serial);

/*! \brief Make a FAT timestamp
 *  \ingroup pico_fat12
 *
 * \param year 1980 to 2107
 * \param month 1 to 12
 * \param day 1 to 31
 * \param hour 0 to 23
 * \param minute 0 to 59
 * \param second 0 to 59; FAT keeps even seconds
 * \return The timestamp, for a fat12_clock_t to return
 */
fat12_time_t fat12_timestamp(unsigned year, unsigned month, unsigned day, unsigned hour, unsigned minute,
                             unsigned second);

/*! \brief The text for a result
 *  \ingroup pico_fat12
 *
 * \param result Any fat12_result_t
 * \return A constant string
 */
const char *fat12_result_string(fat12_result_t result);

#ifdef __cplusplus
}
#endif

#endif /* FAT12_H */
