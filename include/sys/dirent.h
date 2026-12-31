/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Directory entries for <dirent.h>
 *
 * newlib's own <sys/dirent.h> stops the build ("<dirent.h> not supported").
 * pico_fat12_posix puts this one first on the include path, so the standard
 * <dirent.h> works: opendir(), readdir(), readdir_r(), rewinddir(),
 * telldir(), seekdir() and closedir(). "." and ".." are not listed.
 */

#ifndef _SYS_DIRENT_H
#define _SYS_DIRENT_H

#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* "FILENAME.EXT" and its NUL: FAT12_NAME_SIZE */
#ifndef FAT12_NAME_SIZE
#define FAT12_NAME_SIZE 13u
#endif

#define DT_UNKNOWN 0
#define DT_DIR     4
#define DT_REG     8

struct dirent {
    ino_t d_ino;                        /* always 0: FAT has no file numbers */
    unsigned char d_type;               /* DT_REG or DT_DIR */
    char d_name[FAT12_NAME_SIZE];
};

typedef struct fat12_posix_dir DIR;

#ifdef __cplusplus
}
#endif

#endif /* _SYS_DIRENT_H */
