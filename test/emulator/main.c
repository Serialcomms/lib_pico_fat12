/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Test firmware for pico_fat12_posix: newlib's fopen(), fprintf(),
 * fgets(), fseek(), stat(), rename(), opendir(), truncate() and remove()
 * on a FAT12 volume held in RAM. The host tests call the system calls
 * directly; this shows that they are the ones newlib links to. Prints
 * "ALL PASS" on the UART, or the checks that failed.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "pico/stdlib.h"

#include "fat12/fat12_posix.h"

#define DISK_BLOCKS     128u            /* 64 KB */
#define ROOT_ENTRIES    32u
#define LINES           50
#define LINE_LENGTH     14              /* "posix line 00\n" */

static uint8_t disk[DISK_BLOCKS * FAT12_BLOCK_SIZE];
static fat12_volume_t volume;
static int failures;

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            printf("  FAILED line %d: %s\n", __LINE__, #condition); \
            failures++; \
        } \
    } while (0)

/* ---- the disk ---- */

static bool disk_read(void *context, uint32_t lba, uint8_t *buf) {
    (void) context;
    memcpy(buf, disk + lba * FAT12_BLOCK_SIZE, FAT12_BLOCK_SIZE);
    return true;
}

static bool disk_write(void *context, uint32_t lba, const uint8_t *data) {
    (void) context;
    memcpy(disk + lba * FAT12_BLOCK_SIZE, data, FAT12_BLOCK_SIZE);
    return true;
}

static void put16(uint8_t *at, unsigned value) {
    at[0] = (uint8_t) value;
    at[1] = (uint8_t) (value >> 8);
}

/* One reserved block, two FATs of one block, the root, then clusters of
 * one block */
static void format_disk(void) {
    static const uint8_t fat_start[] = { 0xF8, 0xFF, 0xFF };
    uint8_t *boot = disk;

    memset(disk, 0, sizeof(disk));
    put16(boot + 11, FAT12_BLOCK_SIZE);
    boot[13] = 1;                       /* blocks per cluster */
    put16(boot + 14, 1);                /* reserved blocks */
    boot[16] = 2;                       /* FATs */
    put16(boot + 17, ROOT_ENTRIES);
    put16(boot + 19, DISK_BLOCKS);
    boot[21] = 0xF8;                    /* media */
    put16(boot + 22, 1);                /* blocks per FAT */
    put16(boot + 510, 0xAA55);
    memcpy(disk + 1 * FAT12_BLOCK_SIZE, fat_start, sizeof(fat_start));
    memcpy(disk + 2 * FAT12_BLOCK_SIZE, fat_start, sizeof(fat_start));
}

/* ---- the tests ---- */

static void write_lines(const char *path) {
    FILE *file = fopen(path, "w");

    CHECK(file != NULL);
    if (file == NULL) {
        return;
    }
    for (int i = 0; i < LINES; i++) {
        CHECK(fprintf(file, "posix line %02d\n", i) == LINE_LENGTH);
    }
    CHECK(fclose(file) == 0);
}

static void check_lines(const char *path) {
    char line[32];
    char expected[32];
    int lines = 0;
    FILE *file = fopen(path, "r");

    CHECK(file != NULL);
    if (file == NULL) {
        return;
    }
    CHECK(fseek(file, LINE_LENGTH * 10, SEEK_SET) == 0 && ftell(file) == LINE_LENGTH * 10);
    CHECK(fgets(line, sizeof(line), file) != NULL && strcmp(line, "posix line 10\n") == 0);
    rewind(file);
    while (fgets(line, sizeof(line), file) != NULL) {
        snprintf(expected, sizeof(expected), "posix line %02d\n", lines++);
        CHECK(strcmp(line, expected) == 0);
    }
    CHECK(lines == LINES && feof(file) && fclose(file) == 0);
}

static void check_listing(const char *path, const char *only_name) {
    DIR *dir = opendir(path);
    struct dirent *entry;

    CHECK(dir != NULL);
    if (dir == NULL) {
        return;
    }
    entry = readdir(dir);
    CHECK(entry != NULL && strcmp(entry->d_name, only_name) == 0 && entry->d_type == DT_REG);
    CHECK(readdir(dir) == NULL && closedir(dir) == 0);
}

static void append_twice(const char *path) {
    struct stat st;

    for (int i = 0; i < 2; i++) {
        FILE *file = fopen(path, "a");

        CHECK(file != NULL && fputs("appended\n", file) >= 0 && fclose(file) == 0);
    }
    CHECK(stat(path, &st) == 0 && st.st_size == 18);
    CHECK(remove(path) == 0);
}

static void test_c_library(void) {
    struct stat st;
    char cwd[32];

    CHECK(mkdir("/posix", 0777) == 0 && chdir("/posix") == 0);
    CHECK(getcwd(cwd, sizeof(cwd)) == cwd && strcmp(cwd, "/POSIX") == 0);
    write_lines("lines.txt");
    check_lines("/posix/lines.txt");
    CHECK(stat("lines.txt", &st) == 0 && S_ISREG(st.st_mode) && st.st_size == LINE_LENGTH * LINES);
    CHECK(rename("lines.txt", "moved.txt") == 0);
    CHECK(stat("lines.txt", &st) == -1 && errno == ENOENT);
    check_listing(".", "MOVED.TXT");
    CHECK(truncate("moved.txt", LINE_LENGTH) == 0 && stat("moved.txt", &st) == 0 && st.st_size == LINE_LENGTH);
    append_twice("log.txt");
    CHECK(remove("moved.txt") == 0 && chdir("/") == 0 && rmdir("posix") == 0);
    CHECK(fopen("/posix/moved.txt", "r") == NULL && errno == ENOENT);
}

int main(void) {
    fat12_device_t device = { disk_read, disk_write, NULL, NULL, DISK_BLOCKS };
    uint32_t free_before = 0;
    uint32_t free_after = 1;

    stdio_init_all();
    format_disk();
    CHECK(fat12_mount(&volume, &device, NULL) == FAT12_OK);
    CHECK(fat12_free_bytes(&volume, &free_before) == FAT12_OK);
    CHECK(fat12_posix_attach(&volume));
    test_c_library();
    CHECK(fat12_posix_detach());
    CHECK(fat12_free_bytes(&volume, &free_after) == FAT12_OK);
    CHECK(free_after == free_before);               /* nothing left behind */
    CHECK(fat12_unmount(&volume) == FAT12_OK);
    printf(failures ? "FAILED: %d\n" : "ALL PASS\n", failures);
    return failures;
}
