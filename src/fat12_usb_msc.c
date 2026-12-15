/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * lib_pico_fat12 on lib_pico_usb's flash disk; see fat12_usb_msc.h.
 *
 * Blocks go through the flash disk's own sector cache
 * (usb_msc_flash_read_block() and friends), so the file system and the
 * host see one copy of each sector, and flash writes take the same route
 * - flash_safe_execute() - as the host's.
 */

#include <stddef.h>

#include "fat12/fat12_usb_msc.h"

static bool disk_read(void *context, uint32_t lba, uint8_t *buf) {
    return usb_msc_flash_read_block(context, lba, buf);
}

static bool disk_write(void *context, uint32_t lba, const uint8_t *data) {
    return usb_msc_flash_write_block(context, lba, data);
}

static bool disk_sync(void *context) {
    return usb_msc_flash_flush(context);
}

fat12_device_t fat12_usb_msc_device(usb_msc_flash_t *disk) {
    fat12_device_t device = {
        .read = disk_read,
        .write = disk_write,
        .sync = disk_sync,
        .context = disk,
        .block_count = usb_msc_flash_size(disk) / FAT12_BLOCK_SIZE,
    };

    return device;
}

/* Back to the host, with the write protection it had when ejected */
static void give_back(fat12_usb_msc_t *fs) {
    usb_msc_medium_t medium;

    if (fs->msc == NULL || !fs->give_back) {
        return;
    }

    usb_msc_flash_medium(fs->disk, &medium);
    medium.read_only = usb_msc_read_only(fs->msc);
    usb_msc_insert(fs->msc, &medium);
    fs->give_back = false;
}

fat12_result_t fat12_usb_msc_mount(fat12_usb_msc_t *fs, usb_msc_t *msc, usb_msc_flash_t *disk,
                                   fat12_clock_t clock) {
    fat12_device_t device = fat12_usb_msc_device(disk);
    fat12_result_t result;

    fs->msc = msc;
    fs->disk = disk;
    fs->give_back = false;

    if (msc != NULL && usb_msc_present(msc)) {
        fs->give_back = true;
        if (!usb_msc_eject(msc)) {
            give_back(fs);
            return FAT12_IO_ERROR;
        }
    }

    result = fat12_mount(&fs->volume, &device, clock);
    if (result != FAT12_OK) {
        give_back(fs);
    }
    return result;
}

fat12_result_t fat12_usb_msc_unmount(fat12_usb_msc_t *fs) {
    fat12_result_t result = fat12_unmount(&fs->volume);

    give_back(fs);
    return result;
}
