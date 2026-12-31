/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Host tests for lib_pico_fat12. run.sh makes the images with mkfs.fat and
 * mtools, runs this against them, then checks what this wrote with
 * fsck.fat and mtools - so the library is judged by other FAT code, not by
 * reading back its own writes.
 *
 * Usage: test_fat12 WORKDIR
 *   WORKDIR/NAME.img   images made by run.sh
 *   WORKDIR/src/       files run.sh copied onto host.img
 *   WORKDIR/out/       images written here, for run.sh to check
 *   WORKDIR/expect/    what each written file should hold, by image
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "fat12/fat12.h"
#include "ram_device.h"

/* ------------------------------------------------------------------------- */
/* Framework                                                                 */
/* ------------------------------------------------------------------------- */

static int checks_run;
static int checks_failed;
static const char *current_test;
static const char *workdir;

#define CHECK(cond) check((cond), #cond, __LINE__)
#define CHECK_RESULT(expr, expected) check_result((expr), (expected), #expr, __LINE__)

static void check(bool ok, const char *what, int line) {
    checks_run++;
    if (!ok) {
        checks_failed++;
        printf("  FAIL %s:%d: %s\n", current_test, line, what);
    }
}

static void check_result(fat12_result_t got, fat12_result_t expected, const char *what, int line) {
    checks_run++;
    if (got != expected) {
        checks_failed++;
        printf("  FAIL %s:%d: %s gave \"%s\", expected \"%s\"\n", current_test, line, what,
               fat12_result_string(got), fat12_result_string(expected));
    }
}

#define TEST(name) static void name(void); \
    static void run_##name(void) { current_test = #name; printf("%s\n", #name); name(); } \
    static void name(void)

/* ------------------------------------------------------------------------- */
/* Helpers                                                                   */
/* ------------------------------------------------------------------------- */

static ram_device_t ram;
static fat12_device_t device;
static fat12_volume_t volume;

static char *path_in(const char *dir, const char *name) {
    static char buf[512];

    snprintf(buf, sizeof buf, "%s/%s/%s", workdir, dir, name);
    return buf;
}

static bool load_image(const char *name) {
    char path[512];

    snprintf(path, sizeof path, "%s/%s", workdir, name);
    if (!ram_device_load(&ram, path)) {
        printf("  cannot load %s\n", path);
        return false;
    }
    device = ram_device(&ram);
    return true;
}

static void save_image(const char *name) {
    char dir[512];

    snprintf(dir, sizeof dir, "%s/out", workdir);
    mkdir(dir, 0755);
    CHECK(ram_device_save(&ram, path_in("out", name)));
}

static void make_dirs_for(char *path) {
    for (char *p = strchr(path + 1, '/'); p != NULL; p = strchr(p + 1, '/')) {
        *p = '\0';
        mkdir(path, 0755);
        *p = '/';
    }
}

/* What run.sh should find at fat_path on image, via mtools */
static void expect_file(const char *image, const char *fat_path, const uint8_t *data, uint32_t len) {
    char path[512];
    FILE *f;

    snprintf(path, sizeof path, "%s/expect/%s/%s", workdir, image, fat_path);
    make_dirs_for(path);
    f = fopen(path, "wb");
    CHECK(f != NULL);
    if (f != NULL) {
        CHECK(fwrite(data, 1, len, f) == len);
        fclose(f);
    }
}

static void fill(uint8_t *buf, uint32_t len, uint32_t seed) {
    for (uint32_t i = 0; i < len; i++) {
        buf[i] = (uint8_t) (seed * 31u + i * 7u + (i >> 9));
    }
}

static fat12_result_t write_file(const char *path, const uint8_t *data, uint32_t len, uint8_t flags) {
    fat12_file_t file;
    uint32_t written = 0;
    fat12_result_t result = fat12_open(&volume, &file, path, flags);

    if (result != FAT12_OK) {
        return result;
    }
    result = fat12_write(&file, data, len, &written);
    if (result == FAT12_OK && written != len) {
        result = FAT12_IO_ERROR;
    }
    if (result != FAT12_OK) {
        fat12_close(&file);
        return result;
    }
    return fat12_close(&file);
}

static fat12_result_t create_file(const char *path, const uint8_t *data, uint32_t len) {
    return write_file(path, data, len, FAT12_WRITE | FAT12_CREATE | FAT12_TRUNCATE);
}

/* Read the whole file and compare */
static bool file_holds(const char *path, const uint8_t *data, uint32_t len) {
    static uint8_t buf[256 * 1024];
    fat12_file_t file;
    uint32_t got = 0;

    if (fat12_open(&volume, &file, path, FAT12_READ) != FAT12_OK || fat12_size(&file) != len) {
        return false;
    }
    if (fat12_read(&file, buf, sizeof buf, &got) != FAT12_OK || got != len) {
        return false;
    }
    fat12_close(&file);
    return memcmp(buf, data, len) == 0;
}

static bool read_host_file(const char *name, uint8_t *buf, uint32_t max, uint32_t *len) {
    FILE *f = fopen(path_in("src", name), "rb");

    if (f == NULL) {
        return false;
    }
    *len = (uint32_t) fread(buf, 1, max, f);
    fclose(f);
    return true;
}

static int count_entries(const char *dir_path) {
    fat12_dir_t dir;
    fat12_info_t info;
    int count = 0;

    if (fat12_opendir(&volume, &dir, dir_path) != FAT12_OK) {
        return -1;
    }
    while (fat12_readdir(&dir, &info) == FAT12_OK) {
        count++;
    }
    return count;
}

static bool listed(const char *dir_path, const char *name) {
    fat12_dir_t dir;
    fat12_info_t info;

    if (fat12_opendir(&volume, &dir, dir_path) != FAT12_OK) {
        return false;
    }
    while (fat12_readdir(&dir, &info) == FAT12_OK) {
        if (strcmp(info.name, name) == 0) {
            return true;
        }
    }
    return false;
}

/* ------------------------------------------------------------------------- */
/* Mounting                                                                  */
/* ------------------------------------------------------------------------- */

TEST(test_mounts_fat12_images) {
    static const char *const images[] = { "fat12_64k.img", "fat12_512k.img", "fat12_2m.img", "fat12_8m.img" };
    uint32_t free_bytes;

    for (size_t i = 0; i < sizeof images / sizeof images[0]; i++) {
        if (!load_image(images[i])) {
            CHECK(false);
            continue;
        }
        CHECK_RESULT(fat12_mount(&volume, &device, NULL), FAT12_OK);
        CHECK_RESULT(fat12_free_bytes(&volume, &free_bytes), FAT12_OK);
        CHECK(free_bytes > ram.block_count * FAT12_BLOCK_SIZE / 2);
        CHECK_RESULT(fat12_unmount(&volume), FAT12_OK);
        ram_device_free(&ram);
    }
}

TEST(test_reads_the_volume_label) {
    char label[FAT12_LABEL_SIZE];
    uint32_t serial;

    /* mkfs.fat -n SMALL -i 1234ABCD: a root label entry and the boot record */
    CHECK(load_image("fat12_64k.img"));
    CHECK_RESULT(fat12_mount(&volume, &device, NULL), FAT12_OK);
    CHECK_RESULT(fat12_volume_label(&volume, label, &serial), FAT12_OK);
    CHECK(strcmp(label, "SMALL") == 0);
    CHECK(serial == 0x1234ABCDu);
    CHECK_RESULT(fat12_unmount(&volume), FAT12_OK);
    ram_device_free(&ram);

    /* no -n: the boot record says "NO NAME" and there is no label */
    CHECK(load_image("fat12_512k.img"));
    CHECK_RESULT(fat12_mount(&volume, &device, NULL), FAT12_OK);
    CHECK_RESULT(fat12_volume_label(&volume, label, &serial), FAT12_OK);
    CHECK(label[0] == '\0');
    CHECK_RESULT(fat12_unmount(&volume), FAT12_OK);
    CHECK_RESULT(fat12_volume_label(&volume, label, &serial), FAT12_INVALID);
    ram_device_free(&ram);
}

TEST(test_refuses_what_is_not_fat12) {
    CHECK(load_image("fat16_16m.img"));
    CHECK_RESULT(fat12_mount(&volume, &device, NULL), FAT12_NOT_FAT12);

    memset(ram.bytes, 0, FAT12_BLOCK_SIZE);
    CHECK_RESULT(fat12_mount(&volume, &device, NULL), FAT12_NOT_FAT12);

    ram.read_failure = true;
    CHECK_RESULT(fat12_mount(&volume, &device, NULL), FAT12_IO_ERROR);
    ram_device_free(&ram);

    CHECK_RESULT(fat12_open(&volume, &(fat12_file_t) { 0 }, "A.TXT", FAT12_READ), FAT12_INVALID);
}

TEST(test_refuses_a_file_system_larger_than_the_device) {
    CHECK(load_image("fat12_512k.img"));

    /* the boot block says 1024 blocks: one block short of that is refused */
    device.block_count = 1023;
    CHECK_RESULT(fat12_mount(&volume, &device, NULL), FAT12_NOT_FAT12);

    /* exactly the device's size, a larger device, and an unknown size mount */
    device.block_count = 1024;
    CHECK_RESULT(fat12_mount(&volume, &device, NULL), FAT12_OK);
    CHECK_RESULT(fat12_unmount(&volume), FAT12_OK);
    device.block_count = 4096;
    CHECK_RESULT(fat12_mount(&volume, &device, NULL), FAT12_OK);
    CHECK_RESULT(fat12_unmount(&volume), FAT12_OK);
    device.block_count = 0;
    CHECK_RESULT(fat12_mount(&volume, &device, NULL), FAT12_OK);
    CHECK_RESULT(fat12_unmount(&volume), FAT12_OK);
    ram_device_free(&ram);
}

/* ------------------------------------------------------------------------- */
/* Writing, checked by fsck.fat and mtools in run.sh                         */
/* ------------------------------------------------------------------------- */

static uint8_t big[120 * 1024];
static uint8_t other[8192];

static void write_sizes(const char *image) {
    static const struct { const char *path; uint32_t len; } files[] = {
        { "EMPTY.TXT", 0 }, { "ONE.BIN", 1 }, { "B511.BIN", 511 }, { "B512.BIN", 512 },
        { "B513.BIN", 513 }, { "LOGS/C4103.BIN", 4103 }, { "LOGS/2026/BIG.BIN", 100000 },
    };

    for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
        fill(big, files[i].len, (uint32_t) i + 1);
        CHECK_RESULT(create_file(files[i].path, big, files[i].len), FAT12_OK);
        CHECK(file_holds(files[i].path, big, files[i].len));
        expect_file(image, files[i].path, big, files[i].len);
    }
}

static void write_appends(const char *image) {
    for (uint32_t i = 0; i < 7; i++) {
        fill(big + i * 1000, 1000, 50 + i);
        CHECK_RESULT(write_file("APPEND.TXT", big + i * 1000, 1000, FAT12_WRITE | FAT12_CREATE | FAT12_APPEND),
                     FAT12_OK);
    }
    CHECK(file_holds("APPEND.TXT", big, 7000));
    expect_file(image, "APPEND.TXT", big, 7000);
}

/* Cut a file inside a cluster, at a cluster boundary, to nothing, and
 * where there is nothing to cut; the freed clusters come back */
static void cut_one(const char *image, const char *path, uint32_t from, uint32_t to) {
    fat12_file_t file;
    uint32_t done;

    fill(big, from, 90 + to);
    CHECK_RESULT(create_file(path, big, from), FAT12_OK);
    CHECK_RESULT(fat12_open(&volume, &file, path, FAT12_READ | FAT12_WRITE), FAT12_OK);
    CHECK_RESULT(fat12_seek(&file, to), FAT12_OK);
    CHECK_RESULT(fat12_truncate(&file), FAT12_OK);
    CHECK(fat12_size(&file) == to && fat12_tell(&file) == to);
    CHECK_RESULT(fat12_write(&file, "tail", 4, &done), FAT12_OK);       /* the chain still takes a write */
    CHECK_RESULT(fat12_close(&file), FAT12_OK);

    memcpy(big + to, "tail", 4);
    CHECK(file_holds(path, big, to + 4));
    expect_file(image, path, big, to + 4);
}

static void write_truncations(const char *image) {
    fat12_file_t file;
    uint32_t before;
    uint32_t after;

    CHECK_RESULT(fat12_free_bytes(&volume, &before), FAT12_OK);
    cut_one(image, "CUT1.BIN", 20000, 19999);
    cut_one(image, "CUT2.BIN", 20000, 8192);
    cut_one(image, "CUT3.BIN", 20000, 100);
    cut_one(image, "CUT4.BIN", 20000, 0);
    cut_one(image, "CUT5.BIN", 300, 300);
    CHECK_RESULT(fat12_free_bytes(&volume, &after), FAT12_OK);
    CHECK(before - after < 20000 + 8192 + 5 * 4096);                    /* not five whole files */

    CHECK_RESULT(fat12_open(&volume, &file, "CUT1.BIN", FAT12_READ), FAT12_OK);
    CHECK_RESULT(fat12_truncate(&file), FAT12_DENIED);
    CHECK_RESULT(fat12_close(&file), FAT12_OK);
    CHECK_RESULT(fat12_truncate(&file), FAT12_INVALID);
}

/* Overwrite the middle of a file, crossing a block boundary */
static void write_in_place(const char *image) {
    fat12_file_t file;
    uint32_t done;

    fill(big, 3000, 70);
    CHECK_RESULT(create_file("MIDDLE.BIN", big, 3000), FAT12_OK);

    fill(other, 500, 71);
    memcpy(big + 400, other, 500);
    CHECK_RESULT(fat12_open(&volume, &file, "MIDDLE.BIN", FAT12_READ | FAT12_WRITE), FAT12_OK);
    CHECK_RESULT(fat12_seek(&file, 400), FAT12_OK);
    CHECK_RESULT(fat12_write(&file, other, 500, &done), FAT12_OK);
    CHECK(fat12_size(&file) == 3000);
    CHECK_RESULT(fat12_seek(&file, 0), FAT12_OK);
    CHECK_RESULT(fat12_read(&file, other, 3000, &done), FAT12_OK);
    CHECK(done == 3000 && memcmp(other, big, 3000) == 0);
    CHECK_RESULT(fat12_seek(&file, 3001), FAT12_INVALID);
    CHECK_RESULT(fat12_close(&file), FAT12_OK);
    expect_file(image, "MIDDLE.BIN", big, 3000);

    fill(big, 5000, 72);
    CHECK_RESULT(create_file("TRUNC.BIN", big, 5000), FAT12_OK);
    CHECK_RESULT(create_file("TRUNC.BIN", big, 10), FAT12_OK);
    CHECK(file_holds("TRUNC.BIN", big, 10));
    expect_file(image, "TRUNC.BIN", big, 10);
}

static void rename_and_remove(const char *image) {
    fill(other, 300, 80);
    CHECK_RESULT(create_file("OLD.TXT", other, 300), FAT12_OK);
    CHECK_RESULT(fat12_rename(&volume, "OLD.TXT", "NEW.TXT"), FAT12_OK);
    CHECK_RESULT(fat12_stat(&volume, "OLD.TXT", &(fat12_info_t) { 0 }), FAT12_NOT_FOUND);
    CHECK(file_holds("NEW.TXT", other, 300));
    expect_file(image, "NEW.TXT", other, 300);

    fill(other, 600, 81);
    CHECK_RESULT(create_file("MOVE.TXT", other, 600), FAT12_OK);
    CHECK_RESULT(fat12_rename(&volume, "MOVE.TXT", "LOGS/MOVED.TXT"), FAT12_OK);
    CHECK(file_holds("LOGS/MOVED.TXT", other, 600));
    CHECK(!listed("/", "MOVE.TXT"));
    expect_file(image, "LOGS/MOVED.TXT", other, 600);

    CHECK_RESULT(create_file("GONE.TXT", other, 600), FAT12_OK);
    CHECK_RESULT(fat12_remove(&volume, "GONE.TXT"), FAT12_OK);
    CHECK(!listed("/", "GONE.TXT"));

    CHECK_RESULT(fat12_mkdir(&volume, "TMP"), FAT12_OK);
    CHECK_RESULT(fat12_mkdir(&volume, "TMP/INNER"), FAT12_OK);
    CHECK_RESULT(fat12_rmdir(&volume, "TMP"), FAT12_NOT_EMPTY);
    CHECK_RESULT(fat12_rmdir(&volume, "TMP/INNER"), FAT12_OK);
    CHECK_RESULT(fat12_rmdir(&volume, "TMP"), FAT12_OK);

    CHECK_RESULT(fat12_mkdir(&volume, "DIRA"), FAT12_OK);
    CHECK_RESULT(fat12_rename(&volume, "DIRA", "DIRB"), FAT12_OK);
    CHECK_RESULT(fat12_rename(&volume, "DIRB", "LOGS/DIRC"), FAT12_INVALID);
}

/* Enough files in one subdirectory to take it past one cluster */
static void grow_a_directory(const char *image) {
    char path[32];

    CHECK_RESULT(fat12_mkdir(&volume, "MANY"), FAT12_OK);
    for (int i = 0; i < 40; i++) {
        snprintf(path, sizeof path, "MANY/F%02d.TXT", i);
        fill(other, (uint32_t) i, (uint32_t) i + 90);
        CHECK_RESULT(create_file(path, other, (uint32_t) i), FAT12_OK);
        expect_file(image, path + 0, other, (uint32_t) i);
    }
    CHECK(count_entries("MANY") == 40);
    CHECK(file_holds("MANY/F39.TXT", other, 39));
}

static fat12_time_t fixed_clock(void) {
    return fat12_timestamp(2026, 12, 14, 9, 30, 42);
}

static void write_scenario(const char *source, const char *image) {
    fat12_info_t info;

    if (!load_image(source)) {
        CHECK(false);
        return;
    }
    CHECK_RESULT(fat12_mount(&volume, &device, fixed_clock), FAT12_OK);
    CHECK_RESULT(fat12_mkdir(&volume, "LOGS"), FAT12_OK);
    CHECK_RESULT(fat12_mkdir(&volume, "/logs/2026"), FAT12_OK);         /* case ignored */

    write_sizes(image);
    write_appends(image);
    write_in_place(image);
    write_truncations(image);
    rename_and_remove(image);
    grow_a_directory(image);

    CHECK_RESULT(fat12_stat(&volume, "logs\\2026\\big.bin", &info), FAT12_OK);
    CHECK(info.size == 100000 && !info.directory && strcmp(info.name, "BIG.BIN") == 0);
    CHECK(info.modified == fixed_clock());

    CHECK_RESULT(fat12_unmount(&volume), FAT12_OK);
    save_image(image);
    ram_device_free(&ram);
}

TEST(test_writes_files_fsck_and_mtools_accept) {
    write_scenario("fat12_512k.img", "written_512k.img");
    write_scenario("fat12_2m.img", "written_2m.img");
}

/* The same on a disk formatted by lib_pico_usb's flash disk, when run.sh
 * could make one */
TEST(test_writes_on_the_usb_flash_disk_format) {
    char path[512];
    FILE *f;

    snprintf(path, sizeof path, "%s/pico_usb.img", workdir);
    f = fopen(path, "rb");
    if (f == NULL) {
        printf("  skipped: no pico_usb.img (LIB_PICO_USB not given to run.sh)\n");
        return;
    }
    fclose(f);

    /* its label: the chip, here the host build's default */
    {
        char label[FAT12_LABEL_SIZE];
        uint32_t serial;

        CHECK(load_image("pico_usb.img"));
        CHECK_RESULT(fat12_mount(&volume, &device, NULL), FAT12_OK);
        CHECK_RESULT(fat12_volume_label(&volume, label, &serial), FAT12_OK);
        CHECK(strcmp(label, "RP2350-DISK") == 0);
        CHECK_RESULT(fat12_unmount(&volume), FAT12_OK);
        ram_device_free(&ram);
    }

    write_scenario("pico_usb.img", "written_pico_usb.img");
}

/* ------------------------------------------------------------------------- */
/* Files the host wrote                                                      */
/* ------------------------------------------------------------------------- */

static void check_host_file(const char *fat_path, const char *source) {
    static uint8_t expected[64 * 1024];
    uint32_t len;

    CHECK(read_host_file(source, expected, sizeof expected, &len));
    CHECK(file_holds(fat_path, expected, len));
}

TEST(test_reads_files_the_host_wrote) {
    if (!load_image("host.img")) {
        CHECK(false);
        return;
    }
    CHECK_RESULT(fat12_mount(&volume, &device, NULL), FAT12_OK);

    check_host_file("SHORT.TXT", "short.txt");
    check_host_file("LONGFI~1.TXT", "Long File Name.txt");
    check_host_file("MYDOCU~1/REPORT~1.TXT", "Report 2026.txt");
    CHECK(listed("/", "LONGFI~1.TXT"));
    CHECK(listed("MYDOCU~1", "REPORT~1.TXT"));
    CHECK(count_entries("MYDOCU~1") == 1);

    /* read-only, set by mattrib */
    CHECK_RESULT(fat12_open(&volume, &(fat12_file_t) { 0 }, "LOCKED.TXT", FAT12_WRITE), FAT12_DENIED);
    CHECK_RESULT(fat12_remove(&volume, "LOCKED.TXT"), FAT12_DENIED);
    check_host_file("LOCKED.TXT", "locked.txt");

    /* the long name goes with the file: fsck.fat finds no orphans */
    CHECK_RESULT(fat12_remove(&volume, "LONGFI~1.TXT"), FAT12_OK);
    CHECK_RESULT(fat12_rename(&volume, "MYDOCU~1/REPORT~1.TXT", "MYDOCU~1/REPORT.TXT"), FAT12_OK);

    CHECK_RESULT(fat12_unmount(&volume), FAT12_OK);
    save_image("host_after.img");
    ram_device_free(&ram);
}

/* ------------------------------------------------------------------------- */
/* Errors                                                                    */
/* ------------------------------------------------------------------------- */

TEST(test_errors) {
    fat12_file_t file;
    uint32_t done;

    CHECK(load_image("fat12_512k.img"));
    CHECK_RESULT(fat12_mount(&volume, &device, NULL), FAT12_OK);

    CHECK_RESULT(fat12_open(&volume, &file, "NOPE.TXT", FAT12_READ), FAT12_NOT_FOUND);
    CHECK_RESULT(fat12_open(&volume, &file, "NODIR/A.TXT", FAT12_WRITE | FAT12_CREATE), FAT12_NOT_FOUND);
    CHECK_RESULT(fat12_open(&volume, &file, "TOOLONGNAME.TXT", FAT12_WRITE | FAT12_CREATE), FAT12_BAD_NAME);
    CHECK_RESULT(fat12_open(&volume, &file, "A.TEXT", FAT12_WRITE | FAT12_CREATE), FAT12_BAD_NAME);
    CHECK_RESULT(fat12_open(&volume, &file, "A.B.C", FAT12_WRITE | FAT12_CREATE), FAT12_BAD_NAME);
    CHECK_RESULT(fat12_open(&volume, &file, "SP ACE.TXT", FAT12_WRITE | FAT12_CREATE), FAT12_BAD_NAME);
    CHECK_RESULT(fat12_open(&volume, &file, ".TXT", FAT12_WRITE | FAT12_CREATE), FAT12_BAD_NAME);
    CHECK_RESULT(fat12_open(&volume, &file, "/", FAT12_READ), FAT12_IS_A_DIRECTORY);
    CHECK_RESULT(fat12_open(&volume, &file, "A.TXT", FAT12_CREATE), FAT12_INVALID);
    CHECK_RESULT(fat12_open(&volume, &file, "A.TXT", FAT12_READ | FAT12_APPEND), FAT12_INVALID);

    CHECK_RESULT(create_file("A.TXT", (const uint8_t *) "abc", 3), FAT12_OK);
    CHECK_RESULT(fat12_mkdir(&volume, "A.TXT"), FAT12_EXISTS);
    CHECK_RESULT(fat12_mkdir(&volume, "D"), FAT12_OK);
    CHECK_RESULT(fat12_mkdir(&volume, "D"), FAT12_EXISTS);
    CHECK_RESULT(fat12_open(&volume, &file, "D", FAT12_READ), FAT12_IS_A_DIRECTORY);
    CHECK_RESULT(fat12_open(&volume, &file, "A.TXT/X", FAT12_READ), FAT12_NOT_A_DIRECTORY);
    CHECK_RESULT(fat12_remove(&volume, "D"), FAT12_IS_A_DIRECTORY);
    CHECK_RESULT(fat12_rmdir(&volume, "A.TXT"), FAT12_NOT_A_DIRECTORY);
    CHECK_RESULT(fat12_rename(&volume, "A.TXT", "D"), FAT12_EXISTS);
    CHECK_RESULT(fat12_rename(&volume, "D/.", "D/X"), FAT12_INVALID);
    CHECK_RESULT(fat12_rename(&volume, "D/..", "D/Y"), FAT12_INVALID);
    CHECK_RESULT(fat12_stat(&volume, "D/.", &(fat12_info_t) { 0 }), FAT12_OK);
    CHECK_RESULT(fat12_stat(&volume, "D/..", &(fat12_info_t) { 0 }), FAT12_OK);
    CHECK_RESULT(fat12_opendir(&volume, &(fat12_dir_t) { 0 }, "A.TXT"), FAT12_NOT_A_DIRECTORY);

    CHECK_RESULT(fat12_open(&volume, &file, "A.TXT", FAT12_READ), FAT12_OK);
    CHECK_RESULT(fat12_write(&file, "x", 1, &done), FAT12_DENIED);
    CHECK_RESULT(fat12_close(&file), FAT12_OK);
    CHECK_RESULT(fat12_read(&file, other, 1, &done), FAT12_INVALID);

    CHECK_RESULT(fat12_unmount(&volume), FAT12_OK);
    CHECK_RESULT(fat12_mkdir(&volume, "E"), FAT12_INVALID);
    ram_device_free(&ram);
}

/* Fill the disk: the write stops at DISK_FULL with the file intact up to
 * there, and fsck.fat finds nothing wrong */
TEST(test_disk_full) {
    fat12_file_t file;
    uint32_t written = 0;
    uint32_t free_bytes;
    uint32_t total = 0;

    CHECK(load_image("fat12_64k.img"));
    CHECK_RESULT(fat12_mount(&volume, &device, NULL), FAT12_OK);
    CHECK_RESULT(fat12_free_bytes(&volume, &free_bytes), FAT12_OK);

    fill(big, sizeof big, 99);
    CHECK_RESULT(fat12_open(&volume, &file, "FILL.BIN", FAT12_WRITE | FAT12_CREATE), FAT12_OK);
    CHECK_RESULT(fat12_write(&file, big, sizeof big, &written), FAT12_DISK_FULL);
    total = written;
    CHECK(total == free_bytes);
    CHECK_RESULT(fat12_close(&file), FAT12_OK);
    CHECK_RESULT(fat12_free_bytes(&volume, &free_bytes), FAT12_OK);
    CHECK(free_bytes == 0);
    CHECK(file_holds("FILL.BIN", big, total));
    CHECK_RESULT(fat12_mkdir(&volume, "NOROOM"), FAT12_DISK_FULL);

    CHECK_RESULT(fat12_unmount(&volume), FAT12_OK);
    save_image("full_64k.img");
    ram_device_free(&ram);
}

/* The 64 KB image has a 64-entry root directory, one of them its volume
 * label */
TEST(test_root_directory_full) {
    char name[16];
    int created = 0;

    CHECK(load_image("fat12_64k.img"));
    CHECK_RESULT(fat12_mount(&volume, &device, NULL), FAT12_OK);

    for (int i = 0; i < 100; i++) {
        snprintf(name, sizeof name, "R%03d.TXT", i);
        if (create_file(name, NULL, 0) != FAT12_OK) {
            break;
        }
        created++;
    }
    CHECK(created == 63);
    CHECK_RESULT(create_file("ONEMORE.TXT", NULL, 0), FAT12_DIRECTORY_FULL);
    CHECK_RESULT(fat12_remove(&volume, "R010.TXT"), FAT12_OK);
    CHECK_RESULT(create_file("ONEMORE.TXT", NULL, 0), FAT12_OK);        /* reuses the slot */

    CHECK_RESULT(fat12_unmount(&volume), FAT12_OK);
    save_image("root_full_64k.img");
    ram_device_free(&ram);
}

/* A write failing at every possible point gives IO_ERROR, never a crash,
 * and a later mount still works */
TEST(test_write_failures) {
    ram_device_t base;
    int failures_seen = 0;

    CHECK(load_image("fat12_512k.img"));
    base = ram;
    fill(big, 20000, 5);

    for (int32_t fail_at = 0; fail_at < 200; fail_at++) {
        fat12_result_t result;

        ram_device_copy(&ram, &base);
        device = ram_device(&ram);
        CHECK_RESULT(fat12_mount(&volume, &device, NULL), FAT12_OK);
        ram.writes_before_failure = fail_at;

        result = fat12_mkdir(&volume, "DIR");
        if (result == FAT12_OK) {
            result = create_file("DIR/FILE.BIN", big, 20000);
        }
        if (result == FAT12_OK) {
            result = fat12_rename(&volume, "DIR/FILE.BIN", "MOVED.BIN");
        }
        if (result == FAT12_OK) {
            result = fat12_remove(&volume, "MOVED.BIN");
        }

        if (result == FAT12_OK) {
            ram_device_free(&ram);
            break;
        }
        CHECK_RESULT(result, FAT12_IO_ERROR);
        failures_seen++;

        ram.writes_before_failure = -1;
        CHECK_RESULT(fat12_mount(&volume, &device, NULL), FAT12_OK);
        ram_device_free(&ram);
    }

    CHECK(failures_seen > 10);
    ram_device_free(&base);
}

/* Fill the data blocks from first onwards with bytes that read as
 * directory entries */
static void fill_blocks_with_entries(uint32_t first) {
    memset(ram.bytes + first * FAT12_BLOCK_SIZE, 'A', (ram.block_count - first) * FAT12_BLOCK_SIZE);
}

/* Growing a subdirectory: a write failing at any point - a power cut -
 * never leaves the directory pointing at a cluster that was not cleared,
 * which would list whatever the cluster held before as files */
TEST(test_directory_growth_survives_write_failure) {
    ram_device_t base;
    char path[32];
    int entries_per_cluster;
    uint32_t after_grow;
    int failures_seen = 0;

    CHECK(load_image("fat12_512k.img"));
    CHECK_RESULT(fat12_mount(&volume, &device, NULL), FAT12_OK);
    CHECK_RESULT(fat12_mkdir(&volume, "GROW"), FAT12_OK);         /* cluster 2, the first */
    entries_per_cluster = (int) (volume.blocks_per_cluster * FAT12_BLOCK_SIZE / 32u);
    after_grow = volume.data_lba + volume.blocks_per_cluster;
    for (int i = 0; i < entries_per_cluster - 2; i++) {
        snprintf(path, sizeof path, "GROW/F%03d.TXT", i);
        CHECK_RESULT(create_file(path, NULL, 0), FAT12_OK);
    }
    CHECK_RESULT(fat12_unmount(&volume), FAT12_OK);
    fill_blocks_with_entries(after_grow);
    base = ram;

    for (int32_t fail_at = 0; fail_at < 20; fail_at++) {
        fat12_result_t result;
        int listed_count;

        ram_device_copy(&ram, &base);
        device = ram_device(&ram);
        CHECK_RESULT(fat12_mount(&volume, &device, NULL), FAT12_OK);
        ram.writes_before_failure = fail_at;

        result = create_file("GROW/ONEMORE.TXT", NULL, 0);
        ram.writes_before_failure = -1;
        CHECK_RESULT(fat12_mount(&volume, &device, NULL), FAT12_OK);
        listed_count = count_entries("GROW");
        ram_device_free(&ram);

        if (result == FAT12_OK) {
            CHECK(listed_count == entries_per_cluster - 1);
            break;
        }
        CHECK_RESULT(result, FAT12_IO_ERROR);
        CHECK(listed_count == entries_per_cluster - 2);
        failures_seen++;
    }

    CHECK(failures_seen > 0);
    ram_device_free(&base);
}

/* A cluster chain that loops: reads stop, removal ends */
TEST(test_corrupt_chain_does_not_hang) {
    fat12_file_t file;
    uint32_t done;
    uint8_t *fat;

    CHECK(load_image("fat12_512k.img"));
    CHECK_RESULT(fat12_mount(&volume, &device, NULL), FAT12_OK);
    fill(big, 4000, 3);
    CHECK_RESULT(create_file("LOOP.BIN", big, 4000), FAT12_OK);         /* clusters 2..9 */
    CHECK_RESULT(fat12_unmount(&volume), FAT12_OK);

    /* FAT entry for cluster 4 points back to cluster 3, in the first FAT */
    fat = ram.bytes + 1u * FAT12_BLOCK_SIZE;
    fat[6] = 0x03;
    fat[7] = (uint8_t) (fat[7] & 0xF0u);

    CHECK_RESULT(fat12_mount(&volume, &device, NULL), FAT12_OK);
    CHECK_RESULT(fat12_open(&volume, &file, "LOOP.BIN", FAT12_READ), FAT12_OK);
    CHECK_RESULT(fat12_read(&file, big, 4000, &done), FAT12_OK);        /* follows the loop, bounded by size */
    CHECK(done == 4000);
    CHECK_RESULT(fat12_close(&file), FAT12_OK);
    /* freeing goes 2, 3, 4, then back to 3, now free: stops and says so */
    CHECK_RESULT(fat12_remove(&volume, "LOOP.BIN"), FAT12_CORRUPT);
    CHECK_RESULT(fat12_stat(&volume, "LOOP.BIN", &(fat12_info_t) { 0 }), FAT12_NOT_FOUND);
    ram_device_free(&ram);
}

TEST(test_timestamp) {
    fat12_time_t t = fat12_timestamp(2026, 12, 14, 9, 30, 42);

    CHECK((t >> 16) == (((2026u - 1980u) << 9) | (12u << 5) | 14u));
    CHECK((t & 0xFFFFu) == ((9u << 11) | (30u << 5) | 21u));
}

int main(int argc, char **argv) {
    if (argc != 2) {
        printf("usage: %s WORKDIR\n", argv[0]);
        return 2;
    }
    workdir = argv[1];

    run_test_mounts_fat12_images();
    run_test_reads_the_volume_label();
    run_test_refuses_what_is_not_fat12();
    run_test_refuses_a_file_system_larger_than_the_device();
    run_test_writes_files_fsck_and_mtools_accept();
    run_test_writes_on_the_usb_flash_disk_format();
    run_test_reads_files_the_host_wrote();
    run_test_errors();
    run_test_disk_full();
    run_test_root_directory_full();
    run_test_write_failures();
    run_test_directory_growth_survives_write_failure();
    run_test_corrupt_chain_does_not_hang();
    run_test_timestamp();

    printf("\n%d checks, %d failed\n", checks_run, checks_failed);
    return checks_failed == 0 ? 0 : 1;
}
