/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * POSIX layer: whole paths, chdir() and getcwd()
 *
 * The library takes paths from the root. This layer keeps a current
 * directory and hands the library whole paths: "/LOGS/BOOT.TXT". The root
 * itself is "/". Whole paths are upper case, as names are on the volume,
 * so two spellings of one name compare equal.
 */

#include <ctype.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>

#include "posix_internal.h"

#define SEPARATORS "/\\"          /* the library takes either */

static char current_directory[FAT12_POSIX_PATH_MAX] = "/";
static char path_buffers[2][FAT12_POSIX_PATH_MAX];

/* A path being built: "" for the root, else "/name" for each part */
typedef struct {
    char *text;
    size_t length;
} whole_path_t;

static void drop_last_part(whole_path_t *whole) {
    while (whole->length > 0 && whole->text[--whole->length] != '/') {
    }
    whole->text[whole->length] = '\0';
}

static bool add_part(whole_path_t *whole, const char *name, size_t length) {
    if (whole->length + 1 + length >= FAT12_POSIX_PATH_MAX) {
        return false;
    }
    whole->text[whole->length++] = '/';
    for (size_t i = 0; i < length; i++) {
        whole->text[whole->length++] = (char) toupper((unsigned char) name[i]);
    }
    whole->text[whole->length] = '\0';
    return true;
}

/* ".." of the root is the root, as on a POSIX system */
static bool add_one(whole_path_t *whole, const char *name, size_t length) {
    if (length == 0 || (length == 1 && name[0] == '.')) {
        return true;
    }
    if (length == 2 && name[0] == '.' && name[1] == '.') {
        drop_last_part(whole);
        return true;
    }
    return add_part(whole, name, length);
}

static bool add_parts(whole_path_t *whole, const char *path) {
    while (*path != '\0') {
        size_t length = strcspn(path, SEPARATORS);
        if (!add_one(whole, path, length)) {
            return false;
        }
        path += length;
        path += (*path != '\0') ? 1 : 0;
    }
    return true;
}

static bool build(whole_path_t *whole, const char *path) {
    whole->length = 0;
    whole->text[0] = '\0';
    if (strchr(SEPARATORS, path[0]) == NULL && !add_parts(whole, current_directory)) {
        return false;
    }
    return add_parts(whole, path);
}

const char *posix_path(const char *path, posix_path_buffer_t buffer) {
    whole_path_t whole = { .text = path_buffers[buffer] };
    if (path == NULL) {
        errno = EFAULT;
        return NULL;
    }
    if (path[0] == '\0') {
        errno = ENOENT;
        return NULL;
    }
    if (!build(&whole, path)) {
        errno = ENAMETOOLONG;
        return NULL;
    }
    if (whole.length == 0) {
        strcpy(whole.text, "/");
    }
    return whole.text;
}

bool posix_is_root(const char *whole_path) {
    return whole_path[0] == '/' && whole_path[1] == '\0';
}

void posix_reset_current_directory(void) {
    strcpy(current_directory, "/");
}

/* ---- chdir, getcwd ---- */

static int chdir_locked(const char *path) {
    fat12_volume_t *volume = posix_volume();
    const char *whole = posix_path(path, POSIX_PATH_FIRST);
    fat12_info_t info;
    fat12_result_t result;
    if (volume == NULL || whole == NULL) {
        return -1;
    }
    result = fat12_stat(volume, whole, &info);
    if (result != FAT12_OK) {
        return posix_fail(result);
    }
    if (!info.directory) {
        return posix_fail_errno(ENOTDIR);
    }
    strcpy(current_directory, whole);
    return 0;
}

int chdir(const char *path) {
    int result;
    posix_lock();
    result = chdir_locked(path);
    posix_unlock();
    return result;
}

static char *getcwd_locked(char *buffer, size_t size) {
    if (buffer == NULL || size == 0) {
        errno = EINVAL;
        return NULL;
    }
    if (strlen(current_directory) >= size) {
        errno = ERANGE;
        return NULL;
    }
    strcpy(buffer, current_directory);
    return buffer;
}

char *getcwd(char *buffer, size_t size) {
    char *result;
    posix_lock();
    result = getcwd_locked(buffer, size);
    posix_unlock();
    return result;
}
