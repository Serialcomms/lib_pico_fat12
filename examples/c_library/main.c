/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * The C library's own file functions on the disk a Pico shows its USB
 * host. Each boot appends a line to LOGS/BOOT.LOG with fopen() and
 * fprintf(), then lists the directory with opendir() on the default UART.
 * The files are written before USB starts, so the host has nothing to
 * lose; afterwards the board is the disk alone.
 */

#include <dirent.h>
#include <stdio.h>
#include <sys/stat.h>

#include "pico/stdlib.h"
#include "pico/unique_id.h"

#include "pico_usb/usb_device.h"
#include "pico_usb/usb_msc.h"
#include "pico_usb/usb_msc_flash.h"

#include "fat12/fat12_usb_msc.h"
#include "fat12/fat12_posix.h"

static usb_msc_t msc;
static usb_msc_flash_t disk;

static void storage_start(void) {
    static char serial_number[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];
    static const usb_msc_config_t msc_config = {
        .name = "Pico flash disk",
        .vendor = "RPi",
        .product = "Pico C library",
        .revision = "1.0",
        .serial = serial_number,
    };
    usb_msc_medium_t medium;

    pico_get_unique_board_id_string(serial_number, sizeof serial_number);
    if (!usb_msc_init(&msc, &msc_config)) {
        panic("c_library: no async context (no free user IRQ?)");
    }

    /* A blank disk is formatted here */
    if (!usb_msc_flash_init(&disk)) {
        panic("c_library: the flash disk overlaps the program");
    }
    usb_msc_flash_medium(&disk, &medium);
    usb_msc_insert(&msc, &medium);
}

static void append_boot_line(void) {
    FILE *log = fopen("/logs/boot.log", "a");

    if (log == NULL) {
        perror("/logs/boot.log");
        return;
    }
    fprintf(log, "booted\r\n");
    fclose(log);
}

static void list_directory(const char *path) {
    DIR *dir = opendir(path);
    struct dirent *entry;

    if (dir == NULL) {
        perror(path);
        return;
    }
    while ((entry = readdir(dir)) != NULL) {
        printf("  %s%s\n", entry->d_name, entry->d_type == DT_DIR ? "/" : "");
    }
    closedir(dir);
}

static void print_size(const char *path) {
    struct stat st;

    if (stat(path, &st) == 0) {
        printf("%s: %ld bytes\n", path, (long) st.st_size);
    }
}

static void write_files(void) {
    fat12_usb_msc_t fs;
    fat12_result_t result = fat12_usb_msc_mount(&fs, &msc, &disk, NULL);

    if (result != FAT12_OK || !fat12_posix_attach(&fs.volume)) {
        printf("no volume: %s\n", fat12_result_string(result));
        return;
    }

    mkdir("/logs", 0777);               /* EEXIST after the first boot */
    append_boot_line();
    list_directory("/logs");
    print_size("/logs/boot.log");

    fat12_posix_detach();
    fat12_usb_msc_unmount(&fs);
}

int main(void) {
    static const usb_device_config_t device_config = {
        .vendor_id = 0x2E8A,                /* Raspberry Pi */
        .product_id = 0x0018,               /* the disk alone, as flash_files with CONSOLE=uart */
        .device_version = 0x0100,
        .manufacturer = "Serialcomms",
        .product = "Pico C library",
        .max_power_ma = 100,
    };

    stdio_init_all();
    storage_start();
    write_files();
    usb_device_init(&device_config);

    while (true) {
        tight_loop_contents();
    }
}
