/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * fat12_usb_msc against lib_pico_usb's real mass storage driver and flash
 * disk, on that library's simulated USB controller and RAM flash. This
 * program plays the USB host: it sees the disk go while the file system is
 * mounted, is told it changed when it comes back, and then reads the whole
 * disk over SCSI into an image that run.sh checks with fsck.fat and mtools.
 *
 * Built by run.sh when LIB_PICO_USB is given.
 * Usage: test_usb_msc WORKDIR
 */

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "usb_host_mock.h"
#include "usb_internal.h"
#include "async_context_fake.h"
#include "msc_flash_fake.h"

#include "pico_usb/usb_device.h"
#include "pico_usb/usb_std.h"
#include "fat12/fat12_usb_msc.h"

static int checks_run;
static int checks_failed;

#define CHECK(cond) check((cond), #cond, __LINE__)

static void check(bool ok, const char *what, int line) {
    checks_run++;
    if (!ok) {
        checks_failed++;
        printf("  FAIL test_usb_msc.c:%d: %s\n", line, what);
    }
}

#define MSC_EP      1
#define BLOCK       512u

static usb_msc_t msc;
static usb_msc_flash_t disk;

/* ---- the host: enumeration and Bulk-Only Transport ---- */

static bool enumerate(void) {
    uint8_t reply[256];
    uint16_t len;

    sim_bus_reset();
    return sim_get_descriptor(USB_DESCRIPTOR_TYPE_DEVICE, 0, 64, reply, sizeof reply, &len) == SIM_OK
           && sim_set_address(9) == SIM_OK
           && sim_get_descriptor(USB_DESCRIPTOR_TYPE_CONFIGURATION, 0, 255, reply, sizeof reply, &len) == SIM_OK
           && sim_set_configuration(1) == SIM_OK;
}

static sim_result_t send(const uint8_t *packet, uint16_t len) {
    for (int i = 0; i < 100; i++) {
        sim_result_t r = sim_out_send(MSC_EP, packet, len);
        if (r != SIM_NAK) {
            return r;
        }
        async_context_fake_poll_all();
    }
    return SIM_NAK;
}

static sim_result_t receive(uint8_t *packet, uint16_t *len) {
    for (int i = 0; i < 100; i++) {
        sim_result_t r = sim_in_poll(MSC_EP, packet, len);
        if (r != SIM_NAK) {
            return r;
        }
        async_context_fake_poll_all();
    }
    return SIM_NAK;
}

static void clear_in_halt(void) {
    sim_control(0x02, USB_REQUEST_CLEAR_FEATURE, USB_FEATURE_ENDPOINT_HALT, 0x80 | MSC_EP, NULL, 0, NULL, 0, NULL);
    sim_reset_endpoint_toggle(MSC_EP, true);
}

/* One command with data in (or none); returns the CSW status, 0xFF if the
 * transport broke */
static uint8_t command(const uint8_t *cb, uint8_t cb_len, uint8_t *data, uint32_t length) {
    static uint32_t tag = 1;
    uint8_t cbw[31] = { 0x55, 0x53, 0x42, 0x43 };
    uint8_t packet[64];
    uint16_t len;
    uint32_t got = 0;
    sim_result_t r;

    memcpy(cbw + 4, &tag, 4);
    memcpy(cbw + 8, &length, 4);
    cbw[12] = 0x80;
    cbw[14] = cb_len;
    memcpy(cbw + 15, cb, cb_len);
    tag++;

    if (send(cbw, sizeof cbw) != SIM_OK) {
        return 0xFF;
    }

    while (got < length) {
        r = receive(packet, &len);
        if (r == SIM_STALL) {
            clear_in_halt();
            break;
        }
        if (r != SIM_OK) {
            return 0xFF;
        }
        memcpy(data + got, packet, len);
        got += len;
    }

    r = receive(packet, &len);
    if (r == SIM_STALL) {
        clear_in_halt();
        r = receive(packet, &len);
    }
    return (r == SIM_OK && len == 13) ? packet[12] : 0xFF;
}

static uint8_t test_unit_ready(void) {
    static const uint8_t cb[6] = { 0x00 };
    return command(cb, sizeof cb, NULL, 0);
}

static uint8_t read_blocks(uint32_t lba, uint16_t count, uint8_t *data) {
    uint8_t cb[10] = { 0x28 };

    cb[2] = (uint8_t) (lba >> 24);
    cb[3] = (uint8_t) (lba >> 16);
    cb[4] = (uint8_t) (lba >> 8);
    cb[5] = (uint8_t) lba;
    cb[7] = (uint8_t) (count >> 8);
    cb[8] = (uint8_t) count;
    return command(cb, sizeof cb, data, (uint32_t) count * BLOCK);
}

/* ---- the device ---- */

static void bring_up(void) {
    static const usb_msc_config_t msc_config = { .vendor = "RPi", .product = "Flash disk", .revision = "1.0" };
    static const usb_device_config_t device_config = {
        .vendor_id = 0x2E8A, .product_id = 0x0015, .device_version = 0x0100,
        .manufacturer = "Serialcomms", .product = "fat12 test", .max_power_ma = 100,
    };
    usb_msc_medium_t medium;

    sim_reset();
    async_context_fake_reset();
    fake_flash_reset();
    memset(&usb_device, 0, sizeof(usb_device));

    CHECK(usb_msc_init(&msc, &msc_config));
    CHECK(usb_msc_flash_init(&disk));
    usb_msc_flash_medium(&disk, &medium);
    usb_msc_insert(&msc, &medium);
    usb_device_init(&device_config);
    CHECK(enumerate());
    CHECK(test_unit_ready() == 0);
}

static void fill(uint8_t *buf, uint32_t len, uint32_t seed) {
    for (uint32_t i = 0; i < len; i++) {
        buf[i] = (uint8_t) (seed * 13u + i * 3u + (i >> 8));
    }
}

static bool save(const char *workdir, const char *dir, const char *name, const uint8_t *data, uint32_t len) {
    char path[512];
    FILE *f;

    snprintf(path, sizeof path, "%s/%s/%s", workdir, dir, name);
    for (char *p = strchr(path + 1, '/'); p != NULL; p = strchr(p + 1, '/')) {
        *p = '\0';
        mkdir(path, 0755);
        *p = '/';
    }
    f = fopen(path, "wb");
    if (f == NULL) {
        return false;
    }
    fwrite(data, 1, len, f);
    return fclose(f) == 0;
}

int main(int argc, char **argv) {
    static uint8_t data[20000];
    static uint8_t image[PICO_USB_MSC_FLASH_SIZE];
    fat12_usb_msc_t fs;
    fat12_file_t file;
    uint32_t written;
    char expect_dir[256];

    if (argc != 2) {
        return 2;
    }

    printf("test_usb_msc\n");
    bring_up();

    /* mounting takes the disk from the host */
    CHECK(usb_msc_set_read_only(&msc, true));
    CHECK(test_unit_ready() == 1);                  /* the write-protect change */
    CHECK(fat12_usb_msc_mount(&fs, &msc, &disk, NULL) == FAT12_OK);
    CHECK(!usb_msc_present(&msc));
    CHECK(test_unit_ready() == 1);                  /* no medium */

    fill(data, sizeof data, 7);
    CHECK(fat12_mkdir(&fs.volume, "PICO") == FAT12_OK);
    CHECK(fat12_open(&fs.volume, &file, "PICO/DATA.BIN", FAT12_WRITE | FAT12_CREATE) == FAT12_OK);
    CHECK(fat12_write(&file, data, sizeof data, &written) == FAT12_OK && written == sizeof data);
    CHECK(fat12_close(&file) == FAT12_OK);

    /* and unmounting gives it back, still write-protected, as changed */
    CHECK(fat12_usb_msc_unmount(&fs) == FAT12_OK);
    CHECK(usb_msc_present(&msc));
    CHECK(usb_msc_read_only(&msc));
    CHECK(test_unit_ready() == 1);                  /* UNIT ATTENTION, once */
    CHECK(test_unit_ready() == 0);

    /* the host reads the whole disk */
    for (uint32_t lba = 0; lba < PICO_USB_MSC_FLASH_SIZE / BLOCK; lba += 16) {
        CHECK(read_blocks(lba, 16, image + lba * BLOCK) == 0);
    }
    CHECK(save(argv[1], "out", "usb_msc_after.img", image, sizeof image));
    snprintf(expect_dir, sizeof expect_dir, "expect/usb_msc_after.img/PICO");
    CHECK(save(argv[1], expect_dir, "DATA.BIN", data, sizeof data));

    /* a disk the host had ejected stays ejected */
    CHECK(usb_msc_eject(&msc));
    CHECK(fat12_usb_msc_mount(&fs, &msc, &disk, NULL) == FAT12_OK);
    CHECK(fat12_usb_msc_unmount(&fs) == FAT12_OK);
    CHECK(!usb_msc_present(&msc));

    /* no mass storage at all */
    CHECK(fat12_usb_msc_mount(&fs, NULL, &disk, NULL) == FAT12_OK);
    CHECK(fat12_stat(&fs.volume, "PICO/DATA.BIN", &(fat12_info_t) { 0 }) == FAT12_OK);
    CHECK(fat12_usb_msc_unmount(&fs) == FAT12_OK);

    printf("\n%d checks, %d failed\n", checks_run, checks_failed);
    return checks_failed == 0 ? 0 : 1;
}
