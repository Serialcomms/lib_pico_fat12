/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Test firmware for pico_fat12_posix: newlib's fopen(), fprintf(),
 * fgets(), fseek(), stat(), rename(), opendir(), truncate() and remove()
 * on a FAT12 volume held in RAM. The host tests call the system calls
 * directly; this shows that they are the ones newlib links to. Both cores
 * then use the descriptor calls at once (FAT12_POSIX_MULTICORE). Prints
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
#include "pico/multicore.h"

#include "fat12/fat12_posix.h"

#define DISK_BLOCKS     256u            /* 128 KB */
#define CORE_LINES      300u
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

/* ---- both cores in the C library interface ----
 *
 * The descriptor calls are used, not stdio: newlib's FILE table has no
 * lock in an SDK build, so fopen() on two cores at once is not safe. errno
 * is shared by the cores too, so only results are checked. */

#define SHARED_LOG "/shared.log"

static int shared_fd;
static volatile unsigned core_lines[2];
static volatile bool core1_done;
static volatile int core1_failures;

static int core_line(char *line, size_t size, unsigned core, unsigned number) {
    return snprintf(line, size, "core %u line %04u\n", core, number);
}

/* A line a call to a file of this core's own and to the descriptor both
 * cores append to. *turns counts how often the other core got a line in
 * between two of ours. Returns the failures. */
static int core_write_lines(const char *path, unsigned core, unsigned *turns) {
    char line[32];
    unsigned other_seen = core_lines[!core];
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC);
    int failed = fd < 0;

    for (unsigned number = 0; number < CORE_LINES && !failed; number++) {
        int length = core_line(line, sizeof(line), core, number);

        failed = write(fd, line, (size_t) length) != length || write(shared_fd, line, (size_t) length) != length;
        core_lines[core] = number + 1u;
        if (core_lines[!core] != other_seen) {
            other_seen = core_lines[!core];
            (*turns)++;
        }
    }
    return failed + (close(fd) != 0);
}

static bool file_holds_lines(const char *path, unsigned core) {
    char line[32];
    char read_back[32];
    bool same = true;
    int fd = open(path, O_RDONLY);

    for (unsigned number = 0; number < CORE_LINES && same; number++) {
        int length = core_line(line, sizeof(line), core, number);

        same = read(fd, read_back, (size_t) length) == length && memcmp(line, read_back, (size_t) length) == 0;
    }
    return close(fd) == 0 && same;
}

static bool directory_holds_one(const char *path) {
    DIR *dir = opendir(path);
    bool one = dir != NULL && readdir(dir) != NULL && readdir(dir) == NULL;

    return dir != NULL && closedir(dir) == 0 && one;
}

/* Names in a directory of this core's own, while the other core does the
 * same in its own. Runs on either core: returns its failures, prints
 * nothing. */
static int core_work(unsigned core, unsigned *turns) {
    char directory[16];
    char first[32];
    char second[32];
    struct stat st;
    int failed = 0;

    snprintf(directory, sizeof(directory), "/core%u", core);
    snprintf(first, sizeof(first), "/core%u/lines.txt", core);
    snprintf(second, sizeof(second), "/core%u/renamed.txt", core);
    failed += mkdir(directory, 0777) != 0;
    failed += core_write_lines(first, core, turns);
    failed += stat(first, &st) != 0 || st.st_size != (off_t) (CORE_LINES * 17u);
    failed += rename(first, second) != 0;
    failed += !directory_holds_one(directory);
    failed += !file_holds_lines(second, core);
    failed += unlink(second) != 0;
    failed += rmdir(directory) != 0;
    return failed;
}

static void core1_main(void) {
    unsigned turns = 0;

    core1_failures = core_work(1, &turns);
    core1_done = true;
    for (;;) {
        tight_loop_contents();
    }
}

/* Every line whole and in its core's order, however the cores interleaved */
static void check_shared_log(void) {
    char line[32];
    char expected[32];
    unsigned next[2] = { 0, 0 };
    FILE *file = fopen(SHARED_LOG, "r");

    CHECK(file != NULL);
    while (file != NULL && fgets(line, sizeof(line), file) != NULL) {
        unsigned core = line[5] == '1';

        core_line(expected, sizeof(expected), core, next[core]++);
        CHECK(strcmp(line, expected) == 0);
    }
    CHECK(next[0] == CORE_LINES && next[1] == CORE_LINES);
    CHECK(file != NULL && fclose(file) == 0 && remove(SHARED_LOG) == 0);
}

static void test_both_cores(void) {
    unsigned turns = 0;

    shared_fd = open(SHARED_LOG, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND);
    CHECK(shared_fd >= 0);
    multicore_launch_core1(core1_main);
    failures += core_work(0, &turns);
    while (!core1_done) {
        tight_loop_contents();
    }
    failures += core1_failures;
    CHECK(close(shared_fd) == 0);
    printf("the cores took turns %u times\n", turns);
    CHECK(turns >= CORE_LINES / 10u);
    check_shared_log();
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
    test_both_cores();
    CHECK(fat12_posix_detach());
    CHECK(fat12_free_bytes(&volume, &free_after) == FAT12_OK);
    CHECK(free_after == free_before);               /* nothing left behind */
    CHECK(fat12_unmount(&volume) == FAT12_OK);
    printf(failures ? "FAILED: %d\n" : "ALL PASS\n", failures);
    return failures;
}
