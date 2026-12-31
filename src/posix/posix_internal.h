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

#include "fat12/fat12_posix.h"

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
 * Lower case becomes upper case, as the library stores names, and "\\"
 * becomes "/". Written to one of two buffers, so that rename() can hold two. NULL, with
 * errno set, for a NULL, empty or too long path. */
typedef enum { POSIX_PATH_FIRST, POSIX_PATH_SECOND } posix_path_buffer_t;

const char *posix_path(const char *path, posix_path_buffer_t buffer);
bool posix_is_root(const char *whole_path);
void posix_reset_current_directory(void);

void posix_fill_stat(struct stat *st, const fat12_info_t *info);

/* Whether the file at a whole path is open on a descriptor */
bool posix_file_is_open(fat12_volume_t *volume, const char *whole_path);

/* Close every descriptor; false if a close failed */
bool posix_close_all_files(void);

#endif /* FAT12_POSIX_INTERNAL_H */
