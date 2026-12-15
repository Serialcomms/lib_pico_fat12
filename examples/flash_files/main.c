/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * flash_files: the Pico writing files on its own USB flash disk.
 *
 * The board is a USB disk (lib_pico_usb's flash disk, 512 KB, FAT12) and a
 * serial port: a CDC port beside the disk, or with -DCONSOLE=uart the
 * board's default UART, the device then being the disk alone. Each boot it counts itself in BOOTS.TXT and logs a line in
 * LOGS/BOOT.LOG; from the serial console it can list, write, show and
 * remove files. Each time, the disk is ejected from the host while the
 * Pico works on it and given back afterwards, so the host sees the medium
 * change and reads the new contents.
 *
 * Console keys:
 *
 *   l  list       DIR /S, as MS-DOS 6 shows it
 *   a  append     a line with the uptime to LOGS/NOTES.TXT
 *   t  type       show LOGS/NOTES.TXT
 *   x  remove     delete LOGS/NOTES.TXT
 *   f  free       free space
 *   i  insert     give the disk back after the host ejected it
 *   w  protect    write-protect the disk for the host, or allow writes
 *   R  reboot     orderly: the disk is written back first
 *   B  BOOTSEL    reboot into the USB bootloader
 *   h  help
 *
 * LED: what the device sees of the host
 *
 *   on           configured: the host has the device
 *   slow blink   suspended: the bus is quiet (port disabled, or host asleep)
 *   fast blink   powered, not configured: enumerating, or off the bus
 *   off          no power
 *
 * Timestamps: there is no clock, so files are stamped with the build time
 * plus the uptime.
 *
 * BUILD OPTIONS
 *
 *   -DLIB_PICO_USB_PATH=...     lib_pico_usb_Preview checkout (default: beside this repository)
 *   -DUF2_VERSION=V01           suffix of the .uf2 copy, shown on the banner
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pico/stdlib.h"
#include "pico/unique_id.h"

#include "pico_usb/usb_device.h"
#if CONSOLE_UART
#include "hardware/uart.h"
#else
#include "pico_usb/usb_cdc.h"
#endif
#include "pico_usb/usb_msc.h"
#include "pico_usb/usb_msc_flash.h"
#include "fat12/fat12_usb_msc.h"

#include "build_version.h"  /* BUILD_GIT_HASH, generated at build time */

#if PICO_RP2350
#define CHIP_NAME       "RP2350"
#else
#define CHIP_NAME       "RP2040"
#endif

#define NOTES_PATH      "LOGS/NOTES.TXT"
#define SLOW_BLINK_MS   500             /* half period: 1 Hz */
#define FAST_BLINK_MS   100             /* half period: 5 Hz */
#define LIST_DEPTH_MAX  4

static usb_msc_t msc;
static usb_msc_flash_t disk;
static bool port_open;
static bool host_ejected;           /* last seen, for the console notice */

/* ------------------------------------------------------------------------- */
/* Console: the CDC port, or the default UART                                */
/* ------------------------------------------------------------------------- */

#if CONSOLE_UART

static void console_init(void) {
    stdio_uart_init();
}

/* A UART has no notion of a terminal attached: the banner comes once */
static bool console_connected(void) {
    return true;
}

static int console_read_char(void) {
    int c = getchar_timeout_us(0);

    return c == PICO_ERROR_TIMEOUT ? -1 : c;
}

static void console_flush(void) {
    stdio_flush();
    uart_tx_wait_blocking(uart_default);
}

#else

static usb_cdc_t serial;

/* Registered before usb_device_init(): CDC first, then the disk */
static void console_init(void) {
    usb_cdc_init(&serial, NULL);
    usb_cdc_stdio_init(&serial);
}

static bool console_connected(void) {
    return usb_cdc_connected(&serial);
}

static int console_read_char(void) {
    return usb_cdc_read_char(&serial);
}

static void console_flush(void) {
    usb_cdc_write_flush(&serial, 100);
}

#endif

static uint32_t now_s(void) {
    return to_ms_since_boot(get_absolute_time()) / 1000u;
}

/* ------------------------------------------------------------------------- */
/* LED: the device's view of the host                                        */
/* ------------------------------------------------------------------------- */

static void led_write(bool on) {
#if defined(PICO_DEFAULT_LED_PIN)
#if defined(PICO_DEFAULT_LED_PIN_INVERTED) && PICO_DEFAULT_LED_PIN_INVERTED
    gpio_put(PICO_DEFAULT_LED_PIN, !on);
#else
    gpio_put(PICO_DEFAULT_LED_PIN, on);
#endif
#else
    (void) on;
#endif
}

static void led_init(void) {
#if defined(PICO_DEFAULT_LED_PIN)
    gpio_init(PICO_DEFAULT_LED_PIN);
    gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);
#endif
    led_write(false);
}

static bool blink(uint32_t half_period_ms) {
    return (to_ms_since_boot(get_absolute_time()) / half_period_ms) % 2u == 0;
}

static void led_update(void) {
    if (usb_device_is_suspended()) {
        led_write(blink(SLOW_BLINK_MS));
    } else if (usb_device_is_configured()) {
        led_write(true);
    } else {
        led_write(blink(FAST_BLINK_MS));
    }
}

/* ------------------------------------------------------------------------- */
/* Clock: the build time plus the uptime                                     */
/* ------------------------------------------------------------------------- */

static unsigned build_month(void) {
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    const char *found = strstr(months, (const char[]) { __DATE__[0], __DATE__[1], __DATE__[2], '\0' });

    return found != NULL ? (unsigned) (found - months) / 3u + 1u : 1u;
}

/* Within the build day: past midnight it stays at 23:59:58 */
static fat12_time_t build_time_plus_uptime(void) {
    unsigned year = (unsigned) atoi(__DATE__ + 7);
    unsigned day = (unsigned) atoi(__DATE__ + 4);
    uint32_t seconds = (uint32_t) (atoi(__TIME__) * 3600 + atoi(__TIME__ + 3) * 60 + atoi(__TIME__ + 6)) + now_s();

    if (seconds >= 86400u) {
        seconds = 86398u;
    }
    return fat12_timestamp(year, build_month(), day, seconds / 3600u, seconds / 60u % 60u, seconds % 60u);
}

/* ------------------------------------------------------------------------- */
/* Working on the disk                                                       */
/* ------------------------------------------------------------------------- */

static void report(const char *what, fat12_result_t result) {
    if (result != FAT12_OK) {
        printf("%s: %s\r\n", what, fat12_result_string(result));
    }
}

/* Mount (the host loses the disk), run the job, unmount (it gets it back) */
static void with_disk(void (*job)(fat12_volume_t *volume)) {
    fat12_usb_msc_t fs;
    fat12_result_t result = fat12_usb_msc_mount(&fs, &msc, &disk, build_time_plus_uptime);

    if (result != FAT12_OK) {
        report("mount", result);
        return;
    }

    job(&fs.volume);
    report("unmount", fat12_usb_msc_unmount(&fs));
}

static fat12_result_t append_line(fat12_volume_t *volume, const char *path, const char *line) {
    fat12_file_t file;
    uint32_t written;
    fat12_result_t result = fat12_open(volume, &file, path, FAT12_WRITE | FAT12_CREATE | FAT12_APPEND);

    if (result != FAT12_OK) {
        return result;
    }

    result = fat12_write(&file, line, (uint32_t) strlen(line), &written);
    if (result == FAT12_OK) {
        result = fat12_close(&file);
    } else {
        fat12_close(&file);
    }
    return result;
}

/* BOOTS.TXT holds the number of boots so far */
static uint32_t count_boot(fat12_volume_t *volume) {
    char text[16] = "0";
    fat12_file_t file;
    uint32_t got = 0;
    uint32_t boots;

    if (fat12_open(volume, &file, "BOOTS.TXT", FAT12_READ) == FAT12_OK) {
        fat12_read(&file, text, sizeof text - 1, &got);
        text[got] = '\0';
        fat12_close(&file);
    }

    boots = (uint32_t) strtoul(text, NULL, 10) + 1u;
    snprintf(text, sizeof text, "%lu\r\n", (unsigned long) boots);

    if (fat12_open(volume, &file, "BOOTS.TXT", FAT12_WRITE | FAT12_CREATE | FAT12_TRUNCATE) == FAT12_OK) {
        fat12_write(&file, text, (uint32_t) strlen(text), &got);
        report("BOOTS.TXT", fat12_close(&file));
    }
    return boots;
}

static void boot_job(fat12_volume_t *volume) {
    char line[96];
    uint32_t boots = count_boot(volume);
    fat12_result_t result = fat12_mkdir(volume, "LOGS");

    if (result != FAT12_EXISTS) {
        report("mkdir LOGS", result);
    }

    snprintf(line, sizeof line, "boot %lu: flash_files %s (%s) on %s\r\n", (unsigned long) boots, UF2_VERSION,
             BUILD_GIT_HASH, PICO_BOARD);
    report("LOGS/BOOT.LOG", append_line(volume, "LOGS/BOOT.LOG", line));
}

/* ------------------------------------------------------------------------- */
/* Console jobs                                                              */
/* ------------------------------------------------------------------------- */

/* The listing is MS-DOS 6 DIR /S: each directory in turn, then totals */

typedef struct {
    uint32_t files;
    uint32_t bytes;
} dir_totals_t;

/* 54645 -> "54,645" */
static void with_commas(uint32_t value, char *out, size_t size) {
    char digits[11];
    int len = snprintf(digits, sizeof digits, "%lu", (unsigned long) value);
    size_t pos = 0;

    for (int i = 0; i < len && pos + 1 < size; i++) {
        if (i > 0 && (len - i) % 3 == 0 && pos + 2 < size) {
            out[pos++] = ',';
        }
        out[pos++] = digits[i];
    }
    out[pos] = '\0';
}

/* "12-14-26  12:34p" */
static void dos_date_time(fat12_time_t stamp, char *out, size_t size) {
    unsigned date = stamp >> 16;
    unsigned time = stamp & 0xFFFFu;
    unsigned hour = time >> 11;
    unsigned hour12 = hour % 12 == 0 ? 12 : hour % 12;
    char clock[8];

    snprintf(clock, sizeof clock, "%u:%02u%c", hour12, (time >> 5) & 0x3Fu, hour < 12 ? 'a' : 'p');
    snprintf(out, size, "%02u-%02u-%02u  %6s", (date >> 5) & 0x0Fu, date & 0x1Fu, ((date >> 9) + 80u) % 100u,
             clock);
}

/* "BOOTS.TXT" -> "BOOTS", "TXT" */
static void split_name(const char *name, char *base, char *ext) {
    const char *dot = strchr(name, '.');
    size_t len = dot != NULL ? (size_t) (dot - name) : strlen(name);

    memcpy(base, name, len);
    base[len] = '\0';
    strcpy(ext, dot != NULL ? dot + 1 : "");
}

static void print_dir_line(const char *base, const char *ext, fat12_time_t modified) {
    char when[20];

    dos_date_time(modified, when, sizeof when);
    printf("%-8s %-3s <DIR>         %s\r\n", base, ext, when);
}

static void print_file_line(const char *base, const char *ext, uint32_t size, fat12_time_t modified) {
    char when[20];
    char bytes[16];

    dos_date_time(modified, when, sizeof when);
    with_commas(size, bytes, sizeof bytes);
    printf("%-8s %-3s %13s %s\r\n", base, ext, bytes, when);
}

static void print_count(const dir_totals_t *totals) {
    char bytes[16];

    with_commas(totals->bytes, bytes, sizeof bytes);
    printf("%9lu file(s) %14s bytes\r\n", (unsigned long) totals->files, bytes);
}

/* "/LOGS/OLD" -> "A:\LOGS\OLD" */
static void print_heading(const char *path) {
    printf("\r\n Directory of A:\\");
    for (const char *p = *path == '/' ? path + 1 : path; *p != '\0'; p++) {
        putchar(*p == '/' ? '\\' : *p);
    }
    printf("\r\n\r\n");
}

/* One directory's entries; subdirectories are listed after it */
static fat12_result_t list_entries(fat12_volume_t *volume, const char *path, dir_totals_t *totals) {
    fat12_dir_t dir;
    fat12_info_t info;
    char base[9];
    char ext[4];
    fat12_result_t result = fat12_opendir(volume, &dir, path);

    while (result == FAT12_OK && (result = fat12_readdir(&dir, &info)) == FAT12_OK) {
        split_name(info.name, base, ext);
        if (info.directory) {
            print_dir_line(base, ext, info.modified);
        } else {
            print_file_line(base, ext, info.size, info.modified);
            totals->files++;
            totals->bytes += info.size;
        }
    }
    return result == FAT12_END ? FAT12_OK : result;
}

static void list_tree(fat12_volume_t *volume, const char *path, fat12_time_t modified, int depth,
                      dir_totals_t *all, uint32_t *listed);

static void list_subdirectories(fat12_volume_t *volume, const char *path, int depth, dir_totals_t *all,
                                uint32_t *listed) {
    fat12_dir_t dir;
    fat12_info_t info;
    char child[64];

    if (depth >= LIST_DEPTH_MAX || fat12_opendir(volume, &dir, path) != FAT12_OK) {
        return;
    }
    while (fat12_readdir(&dir, &info) == FAT12_OK) {
        if (info.directory) {
            snprintf(child, sizeof child, "%s/%s", path, info.name);
            list_tree(volume, child, info.modified, depth + 1, all, listed);
        }
    }
}

static void list_tree(fat12_volume_t *volume, const char *path, fat12_time_t modified, int depth,
                      dir_totals_t *all, uint32_t *listed) {
    dir_totals_t here = { 0, 0 };
    fat12_result_t result;

    print_heading(path);
    if (depth > 0) {
        print_dir_line(".", "", modified);
        print_dir_line("..", "", modified);
    }
    result = list_entries(volume, path, &here);
    if (result != FAT12_OK) {
        report(path, result);
    }
    print_count(&here);

    all->files += here.files;
    all->bytes += here.bytes;
    (*listed)++;
    list_subdirectories(volume, path, depth, all, listed);
}

static void print_volume(fat12_volume_t *volume) {
    char label[FAT12_LABEL_SIZE];
    uint32_t volume_serial;

    fat12_volume_label(volume, label, &volume_serial);
    if (label[0] != '\0') {
        printf(" Volume in drive A is %s\r\n", label);
    } else {
        printf(" Volume in drive A has no label\r\n");
    }
    if (volume_serial != 0) {
        printf(" Volume Serial Number is %04lX-%04lX\r\n", (unsigned long) (volume_serial >> 16),
               (unsigned long) (volume_serial & 0xFFFFu));
    }
}

static void print_free(fat12_volume_t *volume) {
    uint32_t free_bytes;
    char bytes[16];

    if (fat12_free_bytes(volume, &free_bytes) == FAT12_OK) {
        with_commas(free_bytes, bytes, sizeof bytes);
        printf("%32s bytes free\r\n", bytes);
    }
}

static void list_job(fat12_volume_t *volume) {
    dir_totals_t all = { 0, 0 };
    uint32_t listed = 0;

    printf("\r\nA:\\>DIR /S\r\n\r\n");
    print_volume(volume);
    list_tree(volume, "", 0, 0, &all, &listed);

    if (listed > 1) {
        printf("\r\nTotal files listed:\r\n");
        print_count(&all);
    }
    print_free(volume);
}

static void append_job(fat12_volume_t *volume) {
    char line[48];

    snprintf(line, sizeof line, "note at %lu s\r\n", (unsigned long) now_s());
    report(NOTES_PATH, append_line(volume, NOTES_PATH, line));
    printf("\r\nappended to %s: %s", NOTES_PATH, line);
}

static void type_job(fat12_volume_t *volume) {
    fat12_file_t file;
    char buf[128];
    uint32_t got;
    fat12_result_t result = fat12_open(volume, &file, NOTES_PATH, FAT12_READ);

    printf("\r\n");
    if (result != FAT12_OK) {
        report(NOTES_PATH, result);
        return;
    }

    while (fat12_read(&file, buf, sizeof buf, &got) == FAT12_OK && got > 0) {
        fwrite(buf, 1, got, stdout);
    }
    fat12_close(&file);
}

static void remove_job(fat12_volume_t *volume) {
    fat12_result_t result = fat12_remove(volume, NOTES_PATH);

    printf("\r\n");
    if (result == FAT12_OK) {
        printf("removed %s\r\n", NOTES_PATH);
    } else {
        report(NOTES_PATH, result);
    }
}

static void free_job(fat12_volume_t *volume) {
    uint32_t bytes;
    fat12_result_t result = fat12_free_bytes(volume, &bytes);

    if (result == FAT12_OK) {
        printf("\r\n%lu KB free of %lu KB\r\n", (unsigned long) (bytes / 1024),
               (unsigned long) (usb_msc_flash_size(&disk) / 1024));
    } else {
        report("free", result);
    }
}

/* After a desktop eject the device stays on the bus, so this console is
 * still here to put the disk back; the host is told the medium changed */
static void insert_again(void) {
    usb_msc_medium_t medium;

    if (usb_msc_present(&msc)) {
        printf("\r\nthe disk is already in\r\n");
        return;
    }

    usb_msc_flash_medium(&disk, &medium);
    medium.read_only = usb_msc_read_only(&msc);
    usb_msc_insert(&msc, &medium);
    host_ejected = false;
    printf("\r\ndisk inserted: the host is told the medium changed\r\n");
}

static void toggle_write_protect(void) {
    bool protect = !usb_msc_read_only(&msc);

    usb_msc_set_read_only(&msc, protect);
    printf("\r\nhost write protect %s (the Pico can still write)\r\n", protect ? "on" : "off");
}

static void reboot(bool to_bootsel) {
    printf("\r\n%s\r\n", to_bootsel ? "rebooting to BOOTSEL" : "rebooting");
    console_flush();
    usb_msc_sync(&msc);
    usb_device_reboot(to_bootsel);
}

static void print_help(void) {
    printf("\r\n[l] list  [a] append  [t] type  [x] remove  [f] free  [i] insert  [w] write protect  "
           "[R] reboot  [B] BOOTSEL  [h] help\r\n");
}

static void print_banner(void) {
    printf("\r\nflash_files %s (%s) on %s %s, disk %lu KB at 0x%06lx\r\n", UF2_VERSION, BUILD_GIT_HASH, PICO_BOARD,
           CHIP_NAME, (unsigned long) (usb_msc_flash_size(&disk) / 1024), (unsigned long) usb_msc_flash_offset(&disk));
    print_help();
}

static void handle_key(int key) {
    switch (key) {
        case 'l': with_disk(list_job); break;
        case 'a': with_disk(append_job); break;
        case 't': with_disk(type_job); break;
        case 'x': with_disk(remove_job); break;
        case 'f': with_disk(free_job); break;
        case 'i': insert_again(); break;
        case 'w': toggle_write_protect(); break;
        case 'R': reboot(false); break;
        case 'B': reboot(true); break;
        case '\r': case '\n': break;
        default: print_help(); break;
    }
}

/* Says when the host ejects the disk or gets it back. A local insert
 * clears host_ejected itself, so it is not reported twice. */
static void report_host_eject(void) {
    bool ejected = usb_msc_ejected_by_host(&msc);

    if (ejected == host_ejected) {
        return;
    }
    host_ejected = ejected;

    if (ejected) {
        printf("\r\nthe host ejected the disk: 'i' puts it back\r\n");
    } else if (usb_msc_present(&msc)) {
        printf("\r\nthe disk is back with the host\r\n");
    }
}

static void console_poll(void) {
    bool open = console_connected();
    int key;

    if (open && !port_open) {
        print_banner();
    }
    port_open = open;

    while ((key = console_read_char()) >= 0) {
        handle_key(key);
    }
    report_host_eject();
}

/* ------------------------------------------------------------------------- */
/* Start-up                                                                  */
/* ------------------------------------------------------------------------- */

static void storage_start(void) {
    static char serial_number[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];
    static const usb_msc_config_t msc_config = {
        .name = "Pico flash disk",
        .vendor = "RPi",
        .product = "Pico flash files",
        .revision = "1.0",
        .serial = serial_number,
    };
    usb_msc_medium_t medium;

    pico_get_unique_board_id_string(serial_number, sizeof serial_number);
    if (!usb_msc_init(&msc, &msc_config)) {
        panic("flash_files: no async context (no free user IRQ?)");
    }

    /* A blank disk is formatted here */
    if (!usb_msc_flash_init(&disk)) {
        panic("flash_files: the flash disk overlaps the program");
    }
    usb_msc_flash_medium(&disk, &medium);
    usb_msc_insert(&msc, &medium);
}

int main(void) {
    static const usb_device_config_t device_config = {
        .vendor_id = 0x2E8A,                /* Raspberry Pi */
        .product_id = PRODUCT_ID,           /* 0x0016, or 0x0018 with the UART console */
        .device_version = DEVICE_VERSION,
        .manufacturer = "Serialcomms",
        .product = "Pico flash files",
        .max_power_ma = 100,
    };

    led_init();
    console_init();
    storage_start();

    /* Before USB is up the host has nothing to lose */
    with_disk(boot_job);
    usb_device_init(&device_config);

    while (true) {
        console_poll();
        led_update();
    }
}
