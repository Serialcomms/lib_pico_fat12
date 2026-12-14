/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Writes out a disk as lib_pico_usb's flash disk formats it, using that
 * library's own formatter on its RAM flash stand-in, so the tests can run
 * on exactly that layout. Built by run.sh when LIB_PICO_USB is given.
 */

#include <stdio.h>

#include "pico_usb/usb_msc_flash.h"
#include "msc_flash_fake.h"

/* usb_msc_flash.c takes the USB spin lock; there is no USB here */
void usb_lock_init(void) {
}

uint32_t usb_lock_enter(void) {
    return 0;
}

void usb_lock_exit(uint32_t state) {
    (void) state;
}

int main(int argc, char **argv) {
    static usb_msc_flash_t disk;
    FILE *f;

    if (argc != 2) {
        return 2;
    }

    fake_flash_reset();
    if (!usb_msc_flash_init(&disk) || !usb_msc_flash_was_formatted(&disk)) {
        return 1;
    }

    f = fopen(argv[1], "wb");
    if (f == NULL || fwrite(fake_flash_bytes(usb_msc_flash_offset(&disk)), 1, usb_msc_flash_size(&disk), f)
                         != usb_msc_flash_size(&disk)) {
        return 1;
    }
    return fclose(f) == 0 ? 0 : 1;
}
