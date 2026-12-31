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
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "posix_internal.h"

_Static_assert(sizeof(((struct dirent *) 0)->d_name) == FAT12_NAME_SIZE, "d_name must hold a name of the library");

struct fat12_posix_dir {
    struct fat12_posix_dir *next;       /* in open_dirs */
    bool listed;                        /* in open_dirs: false once the volume is detached */
    fat12_dir_t start;                  /* as opened, for rewinddir() */
    fat12_dir_t listing;
    fat12_info_t info;
    struct dirent entry;
    long position;                      /* entries returned so far, for telldir() */
};

/* Every DIR between opendir() and closedir(): a directory being listed
 * is not removed (its clusters would be read as entries), and
 * fat12_posix_detach() ends them all */
static DIR *open_dirs;

static void list_add(DIR *dir) {
    dir->next = open_dirs;
    dir->listed = true;
    open_dirs = dir;
}

static void list_remove(DIR *dir) {
    DIR **link = &open_dirs;
    while (*link != NULL && *link != dir) {
        link = &(*link)->next;
    }
    if (*link == dir) {
        *link = dir->next;
    }
    dir->listed = false;
}

void posix_end_all_listings(void) {
    while (open_dirs != NULL) {
        list_remove(open_dirs);
    }
}

bool posix_directory_is_listed(fat12_volume_t *volume, const char *whole_path) {
    fat12_dir_t probe;
    if (fat12_opendir(volume, &probe, whole_path) != FAT12_OK) {
        return false;
    }
    for (const DIR *dir = open_dirs; dir != NULL; dir = dir->next) {
        if (dir->start.volume == volume && dir->start.first_cluster == probe.first_cluster) {
            return true;
        }
    }
    return false;
}

static void start_listing(DIR *dir) {
    dir->listing = dir->start;
    dir->position = 0;
}

/* ---- opendir ---- */

static fat12_result_t open_listing(DIR *dir, const char *path) {
    fat12_volume_t *volume = posix_volume();
    const char *whole = volume != NULL ? posix_path(path, POSIX_PATH_FIRST) : NULL;
    if (whole == NULL) {
        return FAT12_END;                           /* errno is set */
    }
    return fat12_opendir(volume, &dir->start, whole);
}

static bool opendir_locked(DIR *dir, const char *path) {
    fat12_result_t result = open_listing(dir, path);
    if (result == FAT12_OK) {
        start_listing(dir);
        list_add(dir);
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

/* The next entry, or NULL at the end (*error 0) or on an error */
static struct dirent *next_entry(DIR *dir, int *error) {
    fat12_result_t result = dir->listed ? fat12_readdir(&dir->listing, &dir->info) : FAT12_INVALID;
    *error = 0;
    if (result == FAT12_OK) {
        return entry_from_info(dir);
    }
    if (result != FAT12_END) {
        *error = posix_errno(result) == EINVAL ? EBADF : posix_errno(result);   /* a handle no longer good */
    }
    return NULL;
}

static struct dirent *next_entry_with_lock(DIR *dir, int *error) {
    struct dirent *entry;
    posix_lock();
    entry = next_entry(dir, error);
    posix_unlock();
    return entry;
}

/* errno is left alone at the end of the directory */
struct dirent *readdir(DIR *dir) {
    struct dirent *entry;
    int error = EBADF;
    entry = dir != NULL ? next_entry_with_lock(dir, &error) : NULL;
    if (error != 0) {
        errno = error;
    }
    return entry;
}

int readdir_r(DIR *dir, struct dirent *entry, struct dirent **result) {
    struct dirent *next;
    int error = EBADF;
    next = dir != NULL ? next_entry_with_lock(dir, &error) : NULL;
    if (next != NULL) {
        *entry = *next;
    }
    *result = next != NULL ? entry : NULL;
    return error;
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
    int error;
    start_listing(dir);
    while (dir->position < position && next_entry(dir, &error) != NULL) {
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
    posix_lock();
    list_remove(dir);
    posix_unlock();
    free(dir);
    return 0;
}
