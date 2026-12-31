/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 */

/** \file fat12_usb_msc.h
 *  \defgroup pico_fat12_usb_msc pico_fat12_usb_msc
 *  \ingroup pico_fat12
 *
 * \brief lib_pico_fat12 on lib_pico_usb's flash disk
 *
 * The host and the device must not use the disk at the same time: the host
 * caches what it reads and does not expect the device to change it. So
 * mounting ejects the disk from the host - it sees the medium go, as if a
 * card were pulled - and unmounting writes everything back and inserts it
 * again; the host is told the medium changed and reads it afresh.
 *
 * \code
 *   fat12_usb_msc_t fs;
 *
 *   if (fat12_usb_msc_mount(&fs, &msc, &disk, NULL) == FAT12_OK) {
 *       fat12_open(&fs.volume, &file, "LOG.TXT", FAT12_WRITE | FAT12_CREATE | FAT12_APPEND);
 *       ...
 *       fat12_close(&file);
 *       fat12_usb_msc_unmount(&fs);
 *   }
 * \endcode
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

/*! \brief A volume mounted on the flash disk
 *  \ingroup pico_fat12_usb_msc
 */
typedef struct {
    fat12_volume_t volume;              /*!< Use this with the fat12_ functions */
    usb_msc_t *msc;
    usb_msc_flash_t *disk;
    bool give_back;                     /*!< Inserted when mounted, so insert again */
} fat12_usb_msc_t;

/*! \brief The flash disk as a fat12_device_t
 *  \ingroup pico_fat12_usb_msc
 *
 * For use without lib_pico_usb's mass storage class, or with the disk already ejected.
 *
 * \param disk An initialised flash disk
 * \return The device, for fat12_mount()
 */
fat12_device_t fat12_usb_msc_device(usb_msc_flash_t *disk);

/*! \brief Eject the disk from the host (writing back what it wrote), then mount
 *  \ingroup pico_fat12_usb_msc
 *
 * \param fs Filled in; fs->volume is the mounted volume
 * \param msc The mass storage function; may be NULL when there is none
 * \param disk The flash disk
 * \param clock Gives the time for new and written entries; may be NULL
 * \return As fat12_mount(). On failure the disk is given back.
 */
fat12_result_t fat12_usb_msc_mount(fat12_usb_msc_t *fs, usb_msc_t *msc, usb_msc_flash_t *disk,
                                   fat12_clock_t clock);

/*! \brief Unmount, write back, and give the disk back to the host with the write protection it had
 *  \ingroup pico_fat12_usb_msc
 *
 * Close the files first.
 *
 * \param fs From fat12_usb_msc_mount()
 * \return As fat12_unmount()
 */
fat12_result_t fat12_usb_msc_unmount(fat12_usb_msc_t *fs);

#ifdef __cplusplus
}
#endif

#endif /* FAT12_USB_MSC_H */
