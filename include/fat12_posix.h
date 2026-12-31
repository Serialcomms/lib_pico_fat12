/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

/** \file fat12_posix.h
 *  \defgroup pico_fat12_posix pico_fat12_posix
 *  \ingroup pico_fat12
 *
 * \brief The newlib system calls behind fopen(), open(), stat(), opendir() and the rest, on one mounted volume
 *
 * Link pico_fat12_posix and the SDK's stubs are replaced. Descriptors 0, 1
 * and 2 still go to the console.
 *
 * \code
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
 * \endcode
 *
 * Names are 8.3, as in fat12.h. Paths separate with "/", "." and ".." are
 * understood, and a path with no leading "/" starts at the current
 * directory (chdir(), getcwd()).
 */

#ifndef FAT12_POSIX_H
#define FAT12_POSIX_H

#include "fat12.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef FAT12_POSIX_MAX_FILES
/*! \brief Files open at once through the C library
 *  \ingroup pico_fat12_posix
 *
 * Each costs a fat12_file_t and a few words. More opens give EMFILE.
 */
#define FAT12_POSIX_MAX_FILES   4
#endif

#ifndef FAT12_POSIX_PATH_MAX
/*! \brief Longest path, with its NUL, once the current directory is put in front
 *  \ingroup pico_fat12_posix
 *
 * Three buffers of this size are held. Longer paths give ENAMETOOLONG.
 */
#define FAT12_POSIX_PATH_MAX    128
#endif

#ifndef FAT12_POSIX_MULTICORE
/*! \brief 1: a mutex around every call here, so that both cores may use the descriptor, name and directory calls
 *  \ingroup pico_fat12_posix
 *
 * fat12_*() calls made directly are not covered. newlib's stdio has no lock
 * of its own: never call fopen() or fclose() on both cores at once.
 */
#define FAT12_POSIX_MULTICORE   0
#endif

/*! \brief Give the C library's file functions a mounted volume
 *  \ingroup pico_fat12_posix
 *
 * The current directory becomes "/". Without a volume every call fails
 * with ENODEV.
 *
 * \param volume A mounted volume; it must stay mounted until fat12_posix_detach()
 * \return false if volume is NULL, is not mounted, or another volume is attached
 */
bool fat12_posix_attach(fat12_volume_t *volume);

/*! \brief Take the volume away again, before fat12_unmount()
 *  \ingroup pico_fat12_posix
 *
 * Files still open are closed, and their descriptor numbers are given out
 * again after the next attach: fclose() every FILE first. A DIR still
 * open gives EBADF until it is closed with closedir().
 *
 * \return false if closing a file failed; the volume is detached all the same
 */
bool fat12_posix_detach(void);

#ifdef __cplusplus
}
#endif

#endif /* FAT12_POSIX_H */
