/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Host only: the library's DIR type, with its
 * functions renamed (pico_opendir, ...) so they do not clash with the host
 * C library's
 */

#ifndef HOST_DIRENT_H
#define HOST_DIRENT_H

#include "sys/dirent.h"

DIR *opendir(const char *path);
struct dirent *readdir(DIR *dir);
int readdir_r(DIR *dir, struct dirent *entry, struct dirent **result);
void rewinddir(DIR *dir);
long telldir(DIR *dir);
void seekdir(DIR *dir, long position);
int closedir(DIR *dir);

#endif /* HOST_DIRENT_H */
