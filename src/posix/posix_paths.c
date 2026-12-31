/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * POSIX layer: whole paths, chdir() and getcwd()
 *
 * The library takes paths from the root. This layer keeps a current
 * directory and hands the library whole paths: "/LOGS/BOOT.TXT". The root
 * itself is "/". Whole paths are spelt one way, so that two spellings of
 * one name compare equal: upper case, as names are on the volume, and
 * without the dots at the end of a name, which 8.3 names do not keep.
 */

#include <ctype.h>
#include <errno.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "posix_internal.h"

#define SEPARATORS "/\\"          /* the library takes either */

static bool is_separator(char c) {
    return c == '/' || c == '\\';
}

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

/* "A." and "A.." are "A"; a name of dots alone is left for the library
 * to refuse */
static size_t without_dots_at_the_end(const char *name, size_t length) {
    size_t kept = length;

    while (kept > 0 && name[kept - 1] == '.') {
        kept--;
    }
    return kept > 0 ? kept : length;
}

static bool add_part(whole_path_t *whole, const char *name, size_t length) {
    length = without_dots_at_the_end(name, length);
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

static bool is_dot(const char *name, size_t length) {
    return length == 1 && name[0] == '.';
}

static bool is_dot_dot(const char *name, size_t length) {
    return length == 2 && name[0] == '.' && name[1] == '.';
}

/* The errno for a path that has to be a directory there already, or 0.
 * "" is the root. */
static int directory_error(const char *whole_path) {
    fat12_volume_t *volume = posix_volume();
    fat12_info_t info;
    fat12_result_t result;
    if (whole_path[0] == '\0') {
        return 0;
    }
    if (volume == NULL) {
        return ENODEV;
    }
    result = fat12_stat(volume, whole_path, &info);
    if (result != FAT12_OK) {
        return posix_errno(result);
    }
    return info.directory ? 0 : ENOTDIR;
}

/* ".." of the root is the root, as on a POSIX system. What ".." leaves
 * has to be a directory: "/file.txt/.." and "/missing/.." are errors.
 * An errno, or 0. */
static int add_one(whole_path_t *whole, const char *name, size_t length) {
    int error = 0;
    if (length == 0 || is_dot(name, length)) {
        return 0;
    }
    if (is_dot_dot(name, length)) {
        error = directory_error(whole->text);
        drop_last_part(whole);
        return error;
    }
    return add_part(whole, name, length) ? 0 : ENAMETOOLONG;
}

static int add_parts(whole_path_t *whole, const char *path) {
    int error = 0;
    while (*path != '\0' && error == 0) {
        size_t length = strcspn(path, SEPARATORS);
        error = add_one(whole, path, length);
        path += length;
        path += (*path != '\0') ? 1 : 0;
    }
    return error;
}

static int build(whole_path_t *whole, const char *path) {
    int error = 0;
    whole->length = 0;
    whole->text[0] = '\0';
    if (!is_separator(path[0])) {
        error = add_parts(whole, current_directory);
    }
    return error == 0 ? add_parts(whole, path) : error;
}

static const char *last_part(const char *path, size_t *length) {
    const char *end = path + strlen(path);
    const char *start = end;
    while (start > path && !is_separator(start[-1])) {
        start--;
    }
    *length = (size_t) (end - start);
    return start;
}

bool posix_path_ends_in_dot(const char *path) {
    size_t length;
    const char *name = last_part(path, &length);
    return is_dot(name, length) || is_dot_dot(name, length);
}

/* "dir/" and "dir/." name what is there only if it is a directory */
static bool names_a_directory(const char *path) {
    return is_separator(path[strlen(path) - 1]) || posix_path_ends_in_dot(path);
}

static int check_argument(const char *path) {
    if (path == NULL) {
        return EFAULT;
    }
    return path[0] == '\0' ? ENOENT : 0;
}

static const char *whole_path(const char *path, posix_path_buffer_t buffer, bool may_be_new) {
    whole_path_t whole = { .text = path_buffers[buffer] };
    int error = check_argument(path);
    if (error == 0) {
        error = build(&whole, path);
    }
    if (error == 0 && names_a_directory(path)) {
        error = directory_error(whole.text);
        error = (error == ENOENT && may_be_new) ? 0 : error;
    }
    if (error != 0) {
        errno = error;
        return NULL;
    }
    if (whole.length == 0) {
        strcpy(whole.text, "/");
    }
    return whole.text;
}

const char *posix_path(const char *path, posix_path_buffer_t buffer) {
    return whole_path(path, buffer, false);
}

const char *posix_path_of_new_directory(const char *path, posix_path_buffer_t buffer) {
    return whole_path(path, buffer, true);
}

bool posix_is_root(const char *whole_path) {
    return whole_path[0] == '/' && whole_path[1] == '\0';
}

void posix_reset_current_directory(void) {
    strcpy(current_directory, "/");
}

/* Names compare as the volume compares them, for ASCII at least */
bool posix_holds_current_directory(const char *whole_path) {
    size_t length = strlen(whole_path);
    return strncasecmp(current_directory, whole_path, length) == 0 &&
           (current_directory[length] == '/' || current_directory[length] == '\0');
}

/* ---- chdir, getcwd ---- */

static int chdir_locked(const char *path) {
    fat12_volume_t *volume = posix_volume();
    const char *whole = volume != NULL ? posix_path(path, POSIX_PATH_FIRST) : NULL;
    fat12_info_t info;
    fat12_result_t result;
    if (whole == NULL) {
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
