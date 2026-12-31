/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * POSIX layer: the attached volume, errno and stat
 */

#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <sys/types.h>

#include "posix_internal.h"

static fat12_volume_t *attached_volume;

/* ---- the volume ---- */

static bool attach_locked(fat12_volume_t *volume) {
    if (volume == NULL || !volume->mounted || attached_volume != NULL) {
        return false;
    }
    attached_volume = volume;
    posix_reset_current_directory();
    return true;
}

bool fat12_posix_attach(fat12_volume_t *volume) {
    bool attached;
    posix_lock();
    attached = attach_locked(volume);
    posix_unlock();
    return attached;
}

bool fat12_posix_detach(void) {
    bool closed;
    posix_lock();
    closed = posix_close_all_files();
    posix_end_all_listings();
    attached_volume = NULL;
    posix_unlock();
    return closed;
}

fat12_volume_t *posix_volume(void) {
    if (attached_volume == NULL) {
        errno = ENODEV;
    }
    return attached_volume;
}

/* ---- errno ---- */

int posix_errno(fat12_result_t result) {
    switch (result) {
    case FAT12_OK:              return 0;
    case FAT12_NOT_FOUND:       return ENOENT;
    case FAT12_EXISTS:          return EEXIST;
    case FAT12_NOT_A_DIRECTORY: return ENOTDIR;
    case FAT12_IS_A_DIRECTORY:  return EISDIR;
    case FAT12_NOT_EMPTY:       return ENOTEMPTY;
    case FAT12_DISK_FULL:       return ENOSPC;
    case FAT12_BAD_NAME:        return EINVAL;
    case FAT12_DENIED:          return EACCES;
    case FAT12_INVALID:         return EINVAL;
    case FAT12_NOT_FAT12:       return ENODEV;
    case FAT12_DIRECTORY_FULL:  return ENOSPC;
    default:                    return EIO;     /* FAT12_IO_ERROR, FAT12_CORRUPT */
    }
}

int posix_fail(fat12_result_t result) {
    errno = posix_errno(result);
    return -1;
}

int posix_fail_errno(int error_number) {
    errno = error_number;
    return -1;
}

/* ---- stat ---- */

#define SECONDS_PER_DAY 86400

/* Days from 1970-01-01 to a date of the Gregorian calendar */
static long days_from_epoch(unsigned year, unsigned month, unsigned day) {
    long shifted_year = (long) year - (month <= 2 ? 1 : 0);        /* the year starts in March */
    long era = shifted_year / 400;
    long year_of_era = shifted_year - era * 400;
    long day_of_year = (153 * ((long) month + (month > 2 ? -3 : 9)) + 2) / 5 + (long) day - 1;
    long day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
    return era * 146097 + day_of_era - 719468;
}

/* A FAT timestamp has no time zone: it is taken as UTC */
static time_t unix_time(fat12_time_t stamp) {
    unsigned date = stamp >> 16;
    unsigned time = stamp & 0xFFFFu;
    unsigned year = 1980 + (date >> 9);
    unsigned month = (date >> 5) & 0x0Fu;
    unsigned day = date & 0x1Fu;
    long seconds = (long) (time >> 11) * 3600 + (long) ((time >> 5) & 0x3Fu) * 60 + (long) (time & 0x1Fu) * 2;
    if (month == 0 || day == 0) {
        return 0;                                   /* no date recorded */
    }
    return (time_t) days_from_epoch(year, month, day) * SECONDS_PER_DAY + seconds;
}

static mode_t stat_mode(const fat12_info_t *info) {
    mode_t mode = info->directory ? (S_IFDIR | S_IRWXU | S_IRWXG | S_IRWXO)
                                  : (S_IFREG | S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP | S_IROTH | S_IWOTH);
    if (info->attributes & FAT12_ATTR_READ_ONLY) {
        mode &= (mode_t) ~(S_IWUSR | S_IWGRP | S_IWOTH);
    }
    return mode;
}

static bool fits_off_t(uint32_t size) {
    return sizeof(off_t) > sizeof(uint32_t) || size <= INT32_MAX;
}

bool posix_fill_stat(struct stat *st, const fat12_info_t *info) {
    if (!fits_off_t(info->size)) {
        errno = EOVERFLOW;
        return false;
    }
    memset(st, 0, sizeof(*st));
    st->st_mode = stat_mode(info);
    st->st_nlink = info->directory ? 2 : 1;
    st->st_size = (off_t) info->size;
    st->st_mtime = unix_time(info->modified);
    st->st_atime = st->st_mtime;
    st->st_ctime = st->st_mtime;
    st->st_blksize = FAT12_BLOCK_SIZE;
    st->st_blocks = (blkcnt_t) (((uint64_t) info->size + FAT12_BLOCK_SIZE - 1) / FAT12_BLOCK_SIZE);
    return true;
}
