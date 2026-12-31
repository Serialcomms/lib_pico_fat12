/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * POSIX layer: system calls that work on names: stat, unlink, rename,
 * link, mkdir and rmdir.
 *
 * rename() is provided here rather than as newlib's _link + _unlink pair:
 * the library renames in place. Like POSIX rename() it replaces an
 * existing target, which the library's own fat12_rename() refuses.
 *
 * The library does not know which files are open, and removing or moving
 * an open file's entry would leave its handle writing to a stale one. So
 * the descriptors are looked through first: EBUSY.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "posix_internal.h"

/* ---- stat ---- */

static int stat_locked(const char *path, struct stat *st) {
    fat12_volume_t *volume = posix_volume();
    const char *whole = volume != NULL ? posix_path(path, POSIX_PATH_FIRST) : NULL;
    fat12_info_t info;
    fat12_result_t result;
    if (whole == NULL) {
        return -1;
    }
    result = posix_sync_written_files();
    if (result == FAT12_OK) {
        result = fat12_stat(volume, whole, &info);
    }
    if (result != FAT12_OK) {
        return posix_fail(result);
    }
    return posix_fill_stat(st, &info) ? 0 : -1;
}

int _stat(const char *path, struct stat *st) {
    int result;
    posix_lock();
    result = stat_locked(path, st);
    posix_unlock();
    return result;
}

/* ---- unlink, link ---- */

static int unlink_locked(const char *path) {
    fat12_volume_t *volume = posix_volume();
    const char *whole = volume != NULL ? posix_path(path, POSIX_PATH_FIRST) : NULL;
    fat12_result_t result;
    if (whole == NULL) {
        return -1;
    }
    if (posix_is_root(whole)) {
        return posix_fail_errno(EPERM);
    }
    if (posix_file_is_open(volume, whole)) {
        return posix_fail_errno(EBUSY);
    }
    result = fat12_remove(volume, whole);
    if (result == FAT12_IS_A_DIRECTORY) {
        return posix_fail_errno(EPERM);         /* POSIX: unlink() of a directory */
    }
    return result == FAT12_OK ? 0 : posix_fail(result);
}

int _unlink(const char *path) {
    int result;
    posix_lock();
    result = unlink_locked(path);
    posix_unlock();
    return result;
}

/* Hard links need a link count; a FAT file has exactly one name */
int _link(const char *existing, const char *new_path) {
    (void) existing;
    (void) new_path;
    return posix_fail_errno(EMLINK);
}

/* ---- rename ---- */

static size_t parent_length(const char *whole_path) {
    return (size_t) (strrchr(whole_path, '/') - whole_path);
}

static bool same_parent(const char *from, const char *to) {
    size_t length = parent_length(from);

    return length == parent_length(to) && memcmp(from, to, length) == 0;
}

/* The target is in the way. POSIX: a file replaces a file, and a directory
 * replaces an empty directory. An errno, or 0 once it is gone. */
static int remove_target(fat12_volume_t *volume, const char *from, const char *to) {
    fat12_info_t source;
    fat12_info_t target;
    fat12_result_t result = fat12_stat(volume, from, &source);
    if (result == FAT12_OK) {
        result = fat12_stat(volume, to, &target);
    }
    if (result != FAT12_OK) {
        return posix_errno(result);
    }
    if (source.directory != target.directory) {
        return target.directory ? EISDIR : ENOTDIR;
    }
    if (source.directory && !same_parent(from, to)) {
        return EINVAL;                      /* the library moves files only: keep the target */
    }
    if (posix_file_is_open(volume, to) || (target.directory && posix_directory_is_listed(volume, to))) {
        return EBUSY;
    }
    result = target.directory ? fat12_rmdir(volume, to) : fat12_remove(volume, to);
    return posix_errno(result);
}

static int rename_replacing(fat12_volume_t *volume, const char *from, const char *to) {
    fat12_result_t result;
    int error;

    if (posix_file_is_open(volume, from)) {
        return EBUSY;
    }
    result = fat12_rename(volume, from, to);
    if (result != FAT12_EXISTS) {
        return posix_errno(result);
    }
    error = remove_target(volume, from, to);
    return error != 0 ? error : posix_errno(fat12_rename(volume, from, to));
}

/* A rename onto itself: nothing to do, if it is there */
static int existing(fat12_volume_t *volume, const char *path) {
    fat12_info_t info;
    return posix_errno(fat12_stat(volume, path, &info));
}

static int rename_locked(const char *old_path, const char *new_path) {
    fat12_volume_t *volume = posix_volume();
    const char *from = volume != NULL ? posix_path(old_path, POSIX_PATH_FIRST) : NULL;
    const char *to = from != NULL ? posix_path_of_new_directory(new_path, POSIX_PATH_SECOND) : NULL;
    int error;
    if (to == NULL) {
        return -1;
    }
    if (posix_is_root(from) || posix_is_root(to) || posix_holds_current_directory(from) ||
        posix_holds_current_directory(to)) {
        return posix_fail_errno(EBUSY);
    }
    error = strcmp(from, to) == 0 ? existing(volume, from) : rename_replacing(volume, from, to);
    return error == 0 ? 0 : posix_fail_errno(error);
}

int rename(const char *old_path, const char *new_path) {
    int result;
    posix_lock();
    result = rename_locked(old_path, new_path);
    posix_unlock();
    return result;
}

/* ---- mkdir, rmdir ---- */

static int mkdir_locked(const char *path) {
    fat12_volume_t *volume = posix_volume();
    const char *whole = volume != NULL ? posix_path_of_new_directory(path, POSIX_PATH_FIRST) : NULL;
    fat12_result_t result;
    if (whole == NULL) {
        return -1;
    }
    if (posix_is_root(whole)) {
        return posix_fail_errno(EEXIST);
    }
    result = fat12_mkdir(volume, whole);
    return result == FAT12_OK ? 0 : posix_fail(result);
}

/* FAT has no permission bits to take the mode */
int mkdir(const char *path, mode_t mode) {
    int result;
    (void) mode;
    posix_lock();
    result = mkdir_locked(path);
    posix_unlock();
    return result;
}

static int rmdir_locked(const char *path) {
    fat12_volume_t *volume = posix_volume();
    const char *whole = volume != NULL ? posix_path(path, POSIX_PATH_FIRST) : NULL;
    fat12_result_t result;
    if (whole == NULL) {
        return -1;
    }
    if (posix_is_root(whole)) {
        return posix_fail_errno(EBUSY);
    }
    if (posix_path_ends_in_dot(path)) {
        return posix_fail_errno(EINVAL);            /* POSIX: rmdir("dir/.") */
    }
    if (posix_holds_current_directory(whole) || posix_directory_is_listed(volume, whole)) {
        return posix_fail_errno(EBUSY);
    }
    result = fat12_rmdir(volume, whole);
    return result == FAT12_OK ? 0 : posix_fail(result);
}

int rmdir(const char *path) {
    int result;
    posix_lock();
    result = rmdir_locked(path);
    posix_unlock();
    return result;
}
