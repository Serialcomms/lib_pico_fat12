/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Shared by the POSIX layer (posix_*.c)
 *
 * File descriptors 0, 1 and 2 are the console. The files of the volume
 * follow from 3.
 */

#ifndef FAT12_POSIX_INTERNAL_H
#define FAT12_POSIX_INTERNAL_H

#include <stdbool.h>
#include <sys/stat.h>

#include "fat12_posix.h"

#define STDIO_FD_COUNT 3

static inline bool is_stdio_fd(int fd) {
    return fd >= 0 && fd < STDIO_FD_COUNT;
}

/* One call of the layer at a time: it has one descriptor table, one current
 * directory and one set of path buffers. Console descriptors do not take
 * it, so a read of stdin holds nobody up. posix_lock.c, or the host tests. */
void posix_lock(void);
void posix_unlock(void);

/* Everything below is called with the lock held */

/* The attached volume, or NULL with errno set to ENODEV */
fat12_volume_t *posix_volume(void);

/* The errno for a result of the library */
int posix_errno(fat12_result_t result);

/* Set errno and return -1 */
int posix_fail(fat12_result_t result);
int posix_fail_errno(int error_number);

/* The whole path for one given to a call: the current directory put in
 * front of a relative one, "." and ".." worked out, repeated "/" removed.
 * A path ending in "/" or "." must name a directory (ENOTDIR, ENOENT).
 * Lower case becomes upper case, as the library stores names, "\\"
 * becomes "/", and dots at the end of a name go: "A." is "A" on the volume.
 * Written to one of two buffers, so that rename() can hold two. NULL, with
 * errno set, for a NULL, empty or too long path. */
typedef enum { POSIX_PATH_FIRST, POSIX_PATH_SECOND } posix_path_buffer_t;

const char *posix_path(const char *path, posix_path_buffer_t buffer);

/* The same for mkdir() and the target of rename(): "new/" may name a
 * directory that is not there yet */
const char *posix_path_of_new_directory(const char *path, posix_path_buffer_t buffer);

/* Whether the last part of a path as given is "." or ".." */
bool posix_path_ends_in_dot(const char *path);
bool posix_is_root(const char *whole_path);
void posix_reset_current_directory(void);

/* Whether a whole path is the current directory or one above it */
bool posix_holds_current_directory(const char *whole_path);

/* false, with errno EOVERFLOW, for a size that off_t cannot hold */
bool posix_fill_stat(struct stat *st, const fat12_info_t *info);

/* Sizes written through descriptors reach their directory entries, for
 * stat() to read */
fat12_result_t posix_sync_written_files(void);

/* Whether a DIR is open on the directory at a whole path */
bool posix_directory_is_listed(fat12_volume_t *volume, const char *whole_path);

/* Every open DIR gives EBADF from now on; closedir() still frees it */
void posix_end_all_listings(void);

/* Whether the file at a whole path is open on a descriptor */
bool posix_file_is_open(fat12_volume_t *volume, const char *whole_path);

/* Close every descriptor; false if a close failed */
bool posix_close_all_files(void);

#endif /* FAT12_POSIX_INTERNAL_H */
