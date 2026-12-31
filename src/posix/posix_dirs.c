/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * POSIX layer: opendir(), readdir() and friends (see
 * include/sys/dirent.h)
 */

#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "posix_internal.h"

_Static_assert(sizeof(((struct dirent *) 0)->d_name) == FAT12_NAME_SIZE, "d_name must hold a name of the library");

struct fat12_posix_dir {
    fat12_dir_t start;                  /* as opened, for rewinddir() */
    fat12_dir_t listing;
    fat12_info_t info;
    struct dirent entry;
    long position;                      /* entries returned so far, for telldir() */
};

static void start_listing(DIR *dir) {
    dir->listing = dir->start;
    dir->position = 0;
}

/* ---- opendir ---- */

static fat12_result_t open_listing(DIR *dir, const char *path) {
    fat12_volume_t *volume = posix_volume();
    const char *whole = posix_path(path, POSIX_PATH_FIRST);
    if (volume == NULL || whole == NULL) {
        return FAT12_END;                           /* errno is set */
    }
    return fat12_opendir(volume, &dir->start, whole);
}

static bool opendir_locked(DIR *dir, const char *path) {
    fat12_result_t result = open_listing(dir, path);
    if (result == FAT12_OK) {
        start_listing(dir);
        return true;
    }
    if (result != FAT12_END) {
        errno = posix_errno(result);
    }
    return false;
}

DIR *opendir(const char *path) {
    DIR *dir = calloc(1, sizeof(DIR));
    bool opened;
    if (dir == NULL) {
        errno = ENOMEM;
        return NULL;
    }
    posix_lock();
    opened = opendir_locked(dir, path);
    posix_unlock();
    if (!opened) {
        free(dir);
        return NULL;
    }
    return dir;
}

/* ---- readdir ---- */

static struct dirent *entry_from_info(DIR *dir) {
    dir->entry.d_ino = 0;
    dir->entry.d_type = dir->info.directory ? DT_DIR : DT_REG;
    memcpy(dir->entry.d_name, dir->info.name, sizeof(dir->entry.d_name));
    dir->position++;
    return &dir->entry;
}

/* The next entry, or NULL at the end (errno unchanged) or on an error */
static struct dirent *next_entry(DIR *dir) {
    fat12_result_t result = fat12_readdir(&dir->listing, &dir->info);
    if (result == FAT12_OK) {
        return entry_from_info(dir);
    }
    if (result != FAT12_END) {
        errno = posix_errno(result) == EINVAL ? EBADF : posix_errno(result);    /* a handle no longer good */
    }
    return NULL;
}

static struct dirent *next_entry_with_lock(DIR *dir) {
    struct dirent *entry;
    posix_lock();
    entry = next_entry(dir);
    posix_unlock();
    return entry;
}

struct dirent *readdir(DIR *dir) {
    if (dir == NULL) {
        errno = EBADF;
        return NULL;
    }
    return next_entry_with_lock(dir);
}

int readdir_r(DIR *dir, struct dirent *entry, struct dirent **result) {
    struct dirent *next;
    if (dir == NULL) {
        return EBADF;
    }
    next = next_entry_with_lock(dir);
    if (next != NULL) {
        *entry = *next;
    }
    *result = next != NULL ? entry : NULL;
    return 0;
}

/* ---- rewinddir, telldir, seekdir, closedir ---- */

void rewinddir(DIR *dir) {
    if (dir != NULL) {
        start_listing(dir);
    }
}

long telldir(DIR *dir) {
    return dir != NULL ? dir->position : -1;
}

static void seekdir_locked(DIR *dir, long position) {
    start_listing(dir);
    while (dir->position < position && next_entry(dir) != NULL) {
    }
}

void seekdir(DIR *dir, long position) {
    if (dir == NULL) {
        return;
    }
    posix_lock();
    seekdir_locked(dir, position);
    posix_unlock();
}

int closedir(DIR *dir) {
    if (dir == NULL) {
        return posix_fail_errno(EBADF);
    }
    free(dir);
    return 0;
}
