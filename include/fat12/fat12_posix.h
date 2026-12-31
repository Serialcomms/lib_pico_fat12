/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * The C library's file functions on a FAT12 volume: the newlib system
 * calls behind fopen(), open(), stat(), opendir() and the rest. Link
 * pico_fat12_posix and the SDK's stubs are replaced. Descriptors 0, 1 and
 * 2 still go to the console.
 *
 *   static fat12_volume_t volume;
 *
 *   fat12_mount(&volume, &device, NULL);
 *   fat12_posix_attach(&volume);
 *
 *   FILE *file = fopen("/logs/boot.txt", "a");
 *   fprintf(file, "started\n");
 *   fclose(file);
 *
 *   fat12_posix_detach();
 *   fat12_unmount(&volume);
 *
 * Names are 8.3, as in fat12.h. Paths separate with "/", "." and ".." are
 * understood, and a path with no leading "/" starts at the current
 * directory (chdir(), getcwd()).
 */

#ifndef FAT12_POSIX_H
#define FAT12_POSIX_H

#include "fat12/fat12.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Files open at once through the C library. Each costs a fat12_file_t and
 * a few words. More opens give EMFILE. */
#ifndef FAT12_POSIX_MAX_FILES
#define FAT12_POSIX_MAX_FILES   4
#endif

/* Longest path, with its NUL, once the current directory is put in front.
 * Three buffers of this size are held. Longer paths give ENAMETOOLONG. */
#ifndef FAT12_POSIX_PATH_MAX
#define FAT12_POSIX_PATH_MAX    128
#endif

/* 1: a mutex around every call here, so that both cores may use the C
 * library's file functions. fat12_*() calls made directly are not
 * covered. */
#ifndef FAT12_POSIX_MULTICORE
#define FAT12_POSIX_MULTICORE   0
#endif

/* Give the C library's file functions a mounted volume, which must stay
 * mounted until fat12_posix_detach(). The current directory becomes "/".
 * false if volume is NULL, is not mounted, or another volume is attached.
 * Without a volume every call fails with ENODEV. */
bool fat12_posix_attach(fat12_volume_t *volume);

/* Take the volume away again, before fat12_unmount(). Files still open
 * are closed; false if closing one failed (the volume is detached all the
 * same). A DIR still open must not be used again, except to closedir()
 * it. */
bool fat12_posix_detach(void);

#ifdef __cplusplus
}
#endif

#endif /* FAT12_POSIX_H */
