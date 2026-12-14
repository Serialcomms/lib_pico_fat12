/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * lib_pico_fat12 on lib_pico_usb's flash disk (pico_fat12_usb_msc).
 *
 * The host and the device must not use the disk at the same time: the host
 * caches what it reads and does not expect the device to change it. So
 * mounting ejects the disk from the host - it sees the medium go, as if a
 * card were pulled - and unmounting writes everything back and inserts it
 * again; the host is told the medium changed and reads it afresh.
 *
 *   fat12_usb_msc_t fs;
 *
 *   if (fat12_usb_msc_mount(&fs, &msc, &disk, NULL) == FAT12_OK) {
 *       fat12_open(&fs.volume, &file, "LOG.TXT", FAT12_WRITE | FAT12_CREATE | FAT12_APPEND);
 *       ...
 *       fat12_close(&file);
 *       fat12_usb_msc_unmount(&fs);
 *   }
 *
 * Keep the mount short, and have the host unmount the disk first where it
 * can: a host with files open on it sees them vanish. Thread context only.
 */

#ifndef FAT12_USB_MSC_H
#define FAT12_USB_MSC_H

#include "fat12/fat12.h"
#include "pico_usb/usb_msc.h"
#include "pico_usb/usb_msc_flash.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    fat12_volume_t volume;              /* use this with the fat12_ functions */
    usb_msc_t *msc;
    usb_msc_flash_t *disk;
    bool give_back;                     /* inserted when mounted, so insert again */
} fat12_usb_msc_t;

/* The flash disk as a fat12_device_t, for use without lib_pico_usb's
 * mass storage class, or with the disk already ejected */
fat12_device_t fat12_usb_msc_device(usb_msc_flash_t *disk);

/* Eject the disk from the host (writing back what it wrote), then mount.
 * msc may be NULL when there is no mass storage function. On failure the
 * disk is given back. */
fat12_result_t fat12_usb_msc_mount(fat12_usb_msc_t *fs, usb_msc_t *msc, usb_msc_flash_t *disk,
                                   fat12_clock_t clock);

/* Unmount (close the files first), write back, and give the disk back to
 * the host with the write protection it had */
fat12_result_t fat12_usb_msc_unmount(fat12_usb_msc_t *fs);

#ifdef __cplusplus
}
#endif

#endif /* FAT12_USB_MSC_H */
