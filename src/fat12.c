/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * FAT12: 8.3 files and directories on a 512-byte block device.
 *
 * Layout (Microsoft's FAT specification, "FAT: General Overview of On-Disk
 * Format"): reserved blocks starting with the boot block, the FATs, the
 * fixed root directory, then the data area in clusters numbered from 2.
 * A FAT12 entry is 12 bits, two entries in three bytes, so one may straddle
 * two blocks; every FAT change is written to all the copies.
 *
 * Everything goes through one block buffer, the window. Each function that
 * reads a directory entry loads its block into the window first and does
 * not keep the pointer past anything else that might load another block.
 *
 * Order of writes, so that a power cut leaves something fsck can mend
 * rather than two files sharing clusters: an entry is removed before its
 * clusters are freed, and a directory's cluster is cleared before the
 * entry or the FAT chain that points to it.
 */

#include <string.h>

#include "fat12/fat12.h"

#define NO_BLOCK                0xFFFFFFFFu
#define ENTRY_SIZE              32u
#define ENTRIES_PER_BLOCK       (FAT12_BLOCK_SIZE / ENTRY_SIZE)
#define NAME_LENGTH             11u

#define FAT_FREE                0x000u
#define FAT_BAD                 0xFF7u
#define FAT_END_MIN             0xFF8u
#define FAT_END                 0xFFFu
#define FAT12_MAX_CLUSTERS      4084u
#define FIRST_CLUSTER           2u

#define ATTR_VOLUME_ID          0x08u
#define ATTR_LONG_NAME          0x0Fu

#define NAME_END                0x00u
#define NAME_DELETED            0xE5u
#define NAME_KANJI_E5           0x05u   /* first byte really 0xE5 */

/* 1 January 1980, 00:00:00 */
#define DEFAULT_TIMESTAMP       ((fat12_time_t) 0x00210000u)

/* Entry offsets */
#define DIR_ATTR                11u
#define DIR_CREATE_TIME         14u
#define DIR_CREATE_DATE         16u
#define DIR_ACCESS_DATE         18u
#define DIR_WRITE_TIME          22u
#define DIR_WRITE_DATE          24u
#define DIR_CLUSTER             26u
#define DIR_SIZE                28u

static const uint8_t dot_name[NAME_LENGTH] = { '.', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ' };
static const uint8_t dotdot_name[NAME_LENGTH] = { '.', '.', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ' };

typedef struct {
    uint32_t lba;
    uint16_t offset;
} entry_ref_t;

typedef struct {
    entry_ref_t ref;
    uint32_t index;
    uint32_t long_name_start;           /* first of the long-name entries before it */
} found_t;

typedef struct {
    bool root;                          /* the path is the root directory itself */
    uint16_t dir_cluster;               /* directory holding the last component */
    uint8_t name[NAME_LENGTH];
} path_t;

/* ------------------------------------------------------------------------- */
/* Little-endian fields                                                      */
/* ------------------------------------------------------------------------- */

static uint16_t get16(const uint8_t *p) {
    return (uint16_t) (p[0] | (p[1] << 8));
}

static uint32_t get32(const uint8_t *p) {
    return (uint32_t) get16(p) | ((uint32_t) get16(p + 2) << 16);
}

static void put16(uint8_t *p, uint32_t value) {
    p[0] = (uint8_t) value;
    p[1] = (uint8_t) (value >> 8);
}

static void put32(uint8_t *p, uint32_t value) {
    put16(p, value);
    put16(p + 2, value >> 16);
}

static uint32_t min_u32(uint32_t a, uint32_t b) {
    return a < b ? a : b;
}

/* ------------------------------------------------------------------------- */
/* The window: one block buffer                                              */
/* ------------------------------------------------------------------------- */

static bool in_first_fat(const fat12_volume_t *v, uint32_t lba) {
    return lba >= v->fat_lba && lba < v->fat_lba + v->fat_blocks;
}

/* A FAT block goes to every copy */
static fat12_result_t window_flush(fat12_volume_t *v) {
    uint8_t copies;

    if (!v->window_dirty) {
        return FAT12_OK;
    }

    copies = in_first_fat(v, v->window_lba) ? v->fat_count : 1;

    for (uint8_t copy = 0; copy < copies; copy++) {
        uint32_t lba = v->window_lba + (uint32_t) copy * v->fat_blocks;

        if (!v->device.write(v->device.context, lba, v->window)) {
            return FAT12_IO_ERROR;
        }
    }

    v->window_dirty = false;
    return FAT12_OK;
}

static fat12_result_t window_load(fat12_volume_t *v, uint32_t lba) {
    fat12_result_t result;

    if (lba == v->window_lba) {
        return FAT12_OK;
    }

    if (lba >= v->block_count) {
        return FAT12_CORRUPT;
    }

    result = window_flush(v);
    if (result != FAT12_OK) {
        return result;
    }

    if (!v->device.read(v->device.context, lba, v->window)) {
        v->window_lba = NO_BLOCK;
        return FAT12_IO_ERROR;
    }

    v->window_lba = lba;
    return FAT12_OK;
}

/* A block about to be overwritten whole: no need to read it first */
static fat12_result_t window_claim(fat12_volume_t *v, uint32_t lba) {
    fat12_result_t result = window_flush(v);

    if (result != FAT12_OK) {
        return result;
    }

    v->window_lba = lba;
    return FAT12_OK;
}

static void window_changed(fat12_volume_t *v) {
    v->window_dirty = true;
}

/* The entry at ref, in the window; NULL if its block cannot be read */
static uint8_t *entry_at(fat12_volume_t *v, entry_ref_t ref) {
    return window_load(v, ref.lba) == FAT12_OK ? v->window + ref.offset : NULL;
}

/* ------------------------------------------------------------------------- */
/* FAT entries                                                               */
/* ------------------------------------------------------------------------- */

static fat12_result_t fat_byte(fat12_volume_t *v, uint32_t offset, uint8_t **byte) {
    fat12_result_t result = window_load(v, v->fat_lba + offset / FAT12_BLOCK_SIZE);

    *byte = v->window + offset % FAT12_BLOCK_SIZE;
    return result;
}

static fat12_result_t fat_get(fat12_volume_t *v, uint16_t cluster, uint16_t *value) {
    uint32_t offset = cluster + cluster / 2u;
    uint8_t *byte;
    uint8_t low;
    fat12_result_t result = fat_byte(v, offset, &byte);

    if (result != FAT12_OK) {
        return result;
    }
    low = *byte;

    result = fat_byte(v, offset + 1, &byte);
    if (result != FAT12_OK) {
        return result;
    }

    if (cluster & 1u) {
        *value = (uint16_t) ((uint32_t) (low >> 4) | ((uint32_t) *byte << 4));
    } else {
        *value = (uint16_t) ((uint32_t) low | (((uint32_t) *byte & 0x0Fu) << 8));
    }
    return FAT12_OK;
}

/* The two bytes may lie in different blocks, so each is changed on its own */
static fat12_result_t fat_set(fat12_volume_t *v, uint16_t cluster, uint16_t value) {
    uint32_t offset = cluster + cluster / 2u;
    uint8_t *byte;
    fat12_result_t result = fat_byte(v, offset, &byte);

    if (result != FAT12_OK) {
        return result;
    }
    if (cluster & 1u) {
        *byte = (uint8_t) (((uint32_t) *byte & 0x0Fu) | ((uint32_t) value << 4));
    } else {
        *byte = (uint8_t) value;
    }
    window_changed(v);

    result = fat_byte(v, offset + 1, &byte);
    if (result != FAT12_OK) {
        return result;
    }
    if (cluster & 1u) {
        *byte = (uint8_t) (value >> 4);
    } else {
        *byte = (uint8_t) (((uint32_t) *byte & 0xF0u) | (((uint32_t) value >> 8) & 0x0Fu));
    }
    window_changed(v);

    return FAT12_OK;
}

static bool cluster_valid(const fat12_volume_t *v, uint16_t cluster) {
    return cluster >= FIRST_CLUSTER && cluster < v->cluster_count + FIRST_CLUSTER;
}

static uint32_t cluster_lba(const fat12_volume_t *v, uint16_t cluster) {
    return v->data_lba + (uint32_t) (cluster - FIRST_CLUSTER) * v->blocks_per_cluster;
}

static uint32_t cluster_bytes(const fat12_volume_t *v) {
    return (uint32_t) v->blocks_per_cluster * FAT12_BLOCK_SIZE;
}

/* The cluster after this one; *end at the end of the chain */
static fat12_result_t fat_next(fat12_volume_t *v, uint16_t cluster, uint16_t *next, bool *end) {
    uint16_t value;
    fat12_result_t result = fat_get(v, cluster, &value);

    if (result != FAT12_OK) {
        return result;
    }

    *end = value >= FAT_END_MIN;
    *next = value;

    return (*end || cluster_valid(v, value)) ? FAT12_OK : FAT12_CORRUPT;
}

/* A free cluster, marked as the end of a chain and linked after prev
 * (0 for a new chain) */
static fat12_result_t allocate_cluster(fat12_volume_t *v, uint16_t prev, uint16_t *cluster) {
    for (uint32_t tried = 0; tried < v->cluster_count; tried++) {
        uint16_t candidate = v->next_free;
        uint16_t after = (uint16_t) (candidate + 1u);
        uint16_t value;
        fat12_result_t result;

        v->next_free = cluster_valid(v, after) ? after : (uint16_t) FIRST_CLUSTER;

        result = fat_get(v, candidate, &value);
        if (result != FAT12_OK) {
            return result;
        }
        if (value != FAT_FREE) {
            continue;
        }

        result = fat_set(v, candidate, FAT_END);
        if (result == FAT12_OK && prev != 0) {
            result = fat_set(v, prev, candidate);
        }
        *cluster = candidate;
        return result;
    }

    return FAT12_DISK_FULL;
}

static fat12_result_t free_chain(fat12_volume_t *v, uint16_t cluster) {
    for (uint32_t count = 0; cluster_valid(v, cluster) && count < v->cluster_count; count++) {
        uint16_t next;
        bool end;
        fat12_result_t result = fat_next(v, cluster, &next, &end);

        if (result == FAT12_OK) {
            result = fat_set(v, cluster, FAT_FREE);
        }
        if (result != FAT12_OK || end) {
            return result;
        }
        cluster = next;
    }

    return FAT12_OK;
}

static fat12_result_t zero_cluster(fat12_volume_t *v, uint16_t cluster) {
    for (uint32_t i = 0; i < v->blocks_per_cluster; i++) {
        fat12_result_t result = window_claim(v, cluster_lba(v, cluster) + i);

        if (result != FAT12_OK) {
            return result;
        }
        memset(v->window, 0, FAT12_BLOCK_SIZE);
        window_changed(v);
    }

    return window_flush(v);
}

/* ------------------------------------------------------------------------- */
/* Time                                                                      */
/* ------------------------------------------------------------------------- */

static fat12_time_t now(const fat12_volume_t *v) {
    return v->clock != NULL ? v->clock() : DEFAULT_TIMESTAMP;
}

static void stamp_written(uint8_t *entry, fat12_time_t time) {
    put16(entry + DIR_WRITE_TIME, time & 0xFFFFu);
    put16(entry + DIR_WRITE_DATE, time >> 16);
    put16(entry + DIR_ACCESS_DATE, time >> 16);
}

static void entry_fill(uint8_t *entry, const uint8_t name[NAME_LENGTH], uint8_t attributes, uint16_t cluster,
                       fat12_time_t time) {
    memset(entry, 0, ENTRY_SIZE);
    memcpy(entry, name, NAME_LENGTH);
    entry[DIR_ATTR] = attributes;
    put16(entry + DIR_CREATE_TIME, time & 0xFFFFu);
    put16(entry + DIR_CREATE_DATE, time >> 16);
    stamp_written(entry, time);
    put16(entry + DIR_CLUSTER, cluster);
}

/* ------------------------------------------------------------------------- */
/* Directories                                                               */
/* ------------------------------------------------------------------------- */

static void dir_begin(fat12_dir_t *dir, fat12_volume_t *v, uint16_t first_cluster) {
    dir->volume = v;
    dir->first_cluster = first_cluster;
    dir->cluster = first_cluster;
    dir->cluster_base = 0;
    dir->index = 0;
}

static fat12_result_t root_ref(const fat12_volume_t *v, uint32_t index, entry_ref_t *ref, bool *beyond) {
    *beyond = index >= v->root_entries;
    ref->lba = v->root_lba + index / ENTRIES_PER_BLOCK;
    ref->offset = (uint16_t) ((index % ENTRIES_PER_BLOCK) * ENTRY_SIZE);
    return FAT12_OK;
}

/* Where entry index of the directory is. Past the end of a subdirectory's
 * chain, *beyond is set and dir->cluster is its last cluster. */
static fat12_result_t dir_ref(fat12_dir_t *dir, uint32_t index, entry_ref_t *ref, bool *beyond) {
    fat12_volume_t *v = dir->volume;
    uint32_t per_cluster = (uint32_t) v->blocks_per_cluster * ENTRIES_PER_BLOCK;
    uint32_t within;

    if (dir->first_cluster == 0) {
        return root_ref(v, index, ref, beyond);
    }

    if (index < dir->cluster_base) {
        dir->cluster = dir->first_cluster;
        dir->cluster_base = 0;
    }

    *beyond = false;
    while (index >= dir->cluster_base + per_cluster) {
        uint16_t next;
        bool end;
        fat12_result_t result = fat_next(v, dir->cluster, &next, &end);

        if (result != FAT12_OK) {
            return result;
        }
        if (end) {
            *beyond = true;
            return FAT12_OK;
        }
        if (dir->cluster_base / per_cluster >= v->cluster_count) {
            return FAT12_CORRUPT;
        }
        dir->cluster = next;
        dir->cluster_base += per_cluster;
    }

    within = index - dir->cluster_base;
    ref->lba = cluster_lba(v, dir->cluster) + within / ENTRIES_PER_BLOCK;
    ref->offset = (uint16_t) ((within % ENTRIES_PER_BLOCK) * ENTRY_SIZE);
    return FAT12_OK;
}

static bool entry_is_long_name(const uint8_t *entry) {
    return (entry[DIR_ATTR] & 0x3Fu) == ATTR_LONG_NAME;
}

static bool entry_is_skipped(const uint8_t *entry) {
    return entry[0] == NAME_DELETED || entry_is_long_name(entry) || (entry[DIR_ATTR] & ATTR_VOLUME_ID);
}

static bool entry_is_directory(const uint8_t *entry) {
    return (entry[DIR_ATTR] & FAT12_ATTR_DIRECTORY) != 0;
}

/* Find name in a directory. Long-name entries just before it are noted,
 * so that removing the file can remove them too. */
static fat12_result_t dir_find(fat12_volume_t *v, uint16_t dir_cluster, const uint8_t name[NAME_LENGTH],
                               found_t *found) {
    fat12_dir_t dir;
    uint32_t long_name_start = 0;

    dir_begin(&dir, v, dir_cluster);

    for (uint32_t index = 0;; index++) {
        entry_ref_t ref;
        bool beyond;
        uint8_t *entry;
        fat12_result_t result = dir_ref(&dir, index, &ref, &beyond);

        if (result != FAT12_OK) {
            return result;
        }
        if (beyond) {
            return FAT12_NOT_FOUND;
        }

        entry = entry_at(v, ref);
        if (entry == NULL) {
            return FAT12_IO_ERROR;
        }
        if (entry[0] == NAME_END) {
            return FAT12_NOT_FOUND;
        }
        if (entry_is_long_name(entry) && entry[0] != NAME_DELETED) {
            continue;                   /* keep long_name_start where the run began */
        }
        if (!entry_is_skipped(entry) && memcmp(entry, name, NAME_LENGTH) == 0) {
            found->ref = ref;
            found->index = index;
            found->long_name_start = long_name_start;
            return FAT12_OK;
        }
        long_name_start = index + 1;
    }
}

/* A new cluster on the end of a subdirectory. It is cleared before the
 * chain points at it, so a power cut in between leaves a lost cluster
 * rather than a directory listing whatever the cluster held before. */
static fat12_result_t dir_grow(fat12_volume_t *v, uint16_t last, uint16_t *cluster) {
    fat12_result_t result;

    *cluster = 0;
    result = allocate_cluster(v, 0, cluster);

    if (result == FAT12_OK) {
        result = zero_cluster(v, *cluster);
    }
    if (result == FAT12_OK) {
        return fat_set(v, last, *cluster);
    }
    if (result != FAT12_DISK_FULL) {
        free_chain(v, *cluster);
    }
    return result;
}

/* A free slot: deleted or never used. A full subdirectory grows by a
 * cluster; the root directory is a fixed size. */
static fat12_result_t dir_free_slot(fat12_volume_t *v, uint16_t dir_cluster, entry_ref_t *slot) {
    fat12_dir_t dir;

    dir_begin(&dir, v, dir_cluster);

    for (uint32_t index = 0;; index++) {
        bool beyond;
        uint8_t *entry;
        uint16_t cluster;
        fat12_result_t result = dir_ref(&dir, index, slot, &beyond);

        if (result != FAT12_OK) {
            return result;
        }

        if (beyond && dir_cluster == 0) {
            return FAT12_DIRECTORY_FULL;
        }

        if (beyond) {
            result = dir_grow(v, dir.cluster, &cluster);
            slot->lba = cluster_lba(v, cluster);
            slot->offset = 0;
            return result;
        }

        entry = entry_at(v, *slot);
        if (entry == NULL) {
            return FAT12_IO_ERROR;
        }
        if (entry[0] == NAME_END || entry[0] == NAME_DELETED) {
            return FAT12_OK;
        }
    }
}

/* Mark entries first..last deleted: a file and its long-name entries */
static fat12_result_t dir_delete(fat12_volume_t *v, uint16_t dir_cluster, uint32_t first, uint32_t last) {
    fat12_dir_t dir;

    dir_begin(&dir, v, dir_cluster);

    for (uint32_t index = first; index <= last; index++) {
        entry_ref_t ref;
        bool beyond;
        uint8_t *entry;
        fat12_result_t result = dir_ref(&dir, index, &ref, &beyond);

        if (result != FAT12_OK) {
            return result;
        }
        if (beyond) {
            return FAT12_CORRUPT;
        }

        entry = entry_at(v, ref);
        if (entry == NULL) {
            return FAT12_IO_ERROR;
        }
        entry[0] = NAME_DELETED;
        window_changed(v);
    }

    return FAT12_OK;
}

/* Only ".", "..", and deleted or long-name entries */
static fat12_result_t dir_is_empty(fat12_volume_t *v, uint16_t dir_cluster, bool *empty) {
    fat12_dir_t dir;

    dir_begin(&dir, v, dir_cluster);
    *empty = true;

    for (uint32_t index = 0;; index++) {
        entry_ref_t ref;
        bool beyond;
        uint8_t *entry;
        fat12_result_t result = dir_ref(&dir, index, &ref, &beyond);

        if (result != FAT12_OK || beyond) {
            return result;
        }

        entry = entry_at(v, ref);
        if (entry == NULL) {
            return FAT12_IO_ERROR;
        }
        if (entry[0] == NAME_END) {
            return FAT12_OK;
        }
        if (entry_is_skipped(entry) || entry[0] == '.') {
            continue;
        }

        *empty = false;
        return FAT12_OK;
    }
}

/* ------------------------------------------------------------------------- */
/* Names and paths                                                           */
/* ------------------------------------------------------------------------- */

static bool name_char_valid(char c) {
    static const char extra[] = "!#$%&'()-@^_`{}~";

    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
        return true;
    }
    return c != '\0' && strchr(extra, c) != NULL;
}

static char upper(char c) {
    return (c >= 'a' && c <= 'z') ? (char) (c - 'a' + 'A') : c;
}

static bool is_separator(char c) {
    return c == '/' || c == '\\';
}

/* One path component, len characters, to the 11-byte padded form */
static fat12_result_t short_name(const char *component, uint32_t len, uint8_t name[NAME_LENGTH]) {
    uint32_t out = 0;
    bool in_extension = false;

    if (len == 1 && component[0] == '.') {
        memcpy(name, dot_name, NAME_LENGTH);
        return FAT12_OK;
    }
    if (len == 2 && component[0] == '.' && component[1] == '.') {
        memcpy(name, dotdot_name, NAME_LENGTH);
        return FAT12_OK;
    }

    memset(name, ' ', NAME_LENGTH);

    for (uint32_t i = 0; i < len; i++) {
        char c = component[i];

        if (c == '.' && !in_extension && out > 0) {
            in_extension = true;
            out = 8;
            continue;
        }
        if (!name_char_valid(c) || out >= (in_extension ? NAME_LENGTH : 8u)) {
            return FAT12_BAD_NAME;
        }
        name[out++] = (uint8_t) upper(c);
    }

    return out == 0 ? FAT12_BAD_NAME : FAT12_OK;
}

static uint32_t component_length(const char *path) {
    uint32_t len = 0;

    while (path[len] != '\0' && !is_separator(path[len])) {
        len++;
    }
    return len;
}

static const char *skip_separators(const char *path) {
    while (is_separator(*path)) {
        path++;
    }
    return path;
}

static uint16_t entry_cluster(const uint8_t *entry) {
    return get16(entry + DIR_CLUSTER);
}

/* Step into the directory named name, inside dir_cluster */
static fat12_result_t enter_directory(fat12_volume_t *v, uint16_t *dir_cluster, const uint8_t name[NAME_LENGTH]) {
    found_t found;
    uint8_t *entry;
    fat12_result_t result = dir_find(v, *dir_cluster, name, &found);

    if (result != FAT12_OK) {
        return result == FAT12_NOT_FOUND ? FAT12_NOT_FOUND : result;
    }

    entry = entry_at(v, found.ref);
    if (entry == NULL) {
        return FAT12_IO_ERROR;
    }
    if (!entry_is_directory(entry)) {
        return FAT12_NOT_A_DIRECTORY;
    }

    *dir_cluster = entry_cluster(entry);       /* ".." to the root is 0 */
    return FAT12_OK;
}

/* The directory holding the path's last component, and that component */
static fat12_result_t resolve(fat12_volume_t *v, const char *path, path_t *out) {
    uint16_t cluster = 0;

    path = skip_separators(path);
    out->root = *path == '\0';
    out->dir_cluster = 0;

    while (*path != '\0') {
        uint32_t len = component_length(path);
        const char *rest = skip_separators(path + len);
        uint8_t name[NAME_LENGTH];
        fat12_result_t result = short_name(path, len, name);

        if (result != FAT12_OK) {
            return result;
        }

        if (*rest == '\0') {
            memcpy(out->name, name, NAME_LENGTH);
            out->dir_cluster = cluster;
            return FAT12_OK;
        }

        result = enter_directory(v, &cluster, name);
        if (result != FAT12_OK) {
            return result;
        }
        path = rest;
    }

    return FAT12_OK;
}

static void name_to_text(const uint8_t *entry, char text[FAT12_NAME_SIZE]) {
    uint32_t out = 0;

    for (uint32_t i = 0; i < 8 && entry[i] != ' '; i++) {
        text[out++] = (char) ((i == 0 && entry[0] == NAME_KANJI_E5) ? NAME_DELETED : entry[i]);
    }

    if (entry[8] != ' ') {
        text[out++] = '.';
        for (uint32_t i = 8; i < NAME_LENGTH && entry[i] != ' '; i++) {
            text[out++] = (char) entry[i];
        }
    }

    text[out] = '\0';
}

static void entry_to_info(const uint8_t *entry, fat12_info_t *info) {
    name_to_text(entry, info->name);
    info->attributes = entry[DIR_ATTR];
    info->directory = entry_is_directory(entry);
    info->size = info->directory ? 0 : get32(entry + DIR_SIZE);
    info->modified = ((fat12_time_t) get16(entry + DIR_WRITE_DATE) << 16) | get16(entry + DIR_WRITE_TIME);
}

/* ------------------------------------------------------------------------- */
/* Mount                                                                     */
/* ------------------------------------------------------------------------- */

static bool power_of_two(uint32_t value) {
    return value != 0 && (value & (value - 1)) == 0;
}

/* The BIOS parameter block, and the cluster count that makes it FAT12 */
static fat12_result_t read_geometry(fat12_volume_t *v, const uint8_t *boot) {
    uint16_t reserved = get16(boot + 14);
    uint32_t total = get16(boot + 19) != 0 ? get16(boot + 19) : get32(boot + 32);
    uint32_t root_blocks;
    uint32_t clusters;

    v->blocks_per_cluster = boot[13];
    v->fat_count = boot[16];
    v->root_entries = get16(boot + 17);
    v->fat_blocks = get16(boot + 22);

    if (boot[510] != 0x55 || boot[511] != 0xAA || get16(boot + 11) != FAT12_BLOCK_SIZE
        || !power_of_two(v->blocks_per_cluster) || reserved == 0 || v->fat_count == 0 || v->fat_blocks == 0
        || v->root_entries == 0 || (v->root_entries % ENTRIES_PER_BLOCK) != 0) {
        return FAT12_NOT_FAT12;
    }

    root_blocks = v->root_entries / ENTRIES_PER_BLOCK;
    v->fat_lba = reserved;
    v->root_lba = reserved + (uint32_t) v->fat_count * v->fat_blocks;
    v->data_lba = v->root_lba + root_blocks;

    if (v->data_lba >= total) {
        return FAT12_NOT_FAT12;
    }

    clusters = (total - v->data_lba) / v->blocks_per_cluster;
    if (clusters == 0 || clusters > FAT12_MAX_CLUSTERS
        || (uint32_t) v->fat_blocks * FAT12_BLOCK_SIZE * 2u / 3u < clusters + FIRST_CLUSTER) {
        return FAT12_NOT_FAT12;
    }

    v->cluster_count = (uint16_t) clusters;
    v->block_count = total;
    return FAT12_OK;
}

/* A boot block claiming more blocks than the device has is not trusted */
static bool fits_device(const fat12_volume_t *v) {
    return v->device.block_count == 0 || v->block_count <= v->device.block_count;
}

fat12_result_t fat12_mount(fat12_volume_t *volume, const fat12_device_t *device, fat12_clock_t clock) {
    fat12_result_t result;

    memset(volume, 0, sizeof(*volume));
    volume->device = *device;
    volume->clock = clock;
    volume->window_lba = NO_BLOCK;

    if (!device->read(device->context, 0, volume->window)) {
        return FAT12_IO_ERROR;
    }

    result = read_geometry(volume, volume->window);
    if (result != FAT12_OK) {
        return result;
    }
    if (!fits_device(volume)) {
        return FAT12_NOT_FAT12;
    }

    volume->window_lba = 0;
    volume->next_free = FIRST_CLUSTER;
    volume->mounted = true;
    return FAT12_OK;
}

fat12_result_t fat12_sync(fat12_volume_t *volume) {
    fat12_result_t result;

    if (!volume->mounted) {
        return FAT12_INVALID;
    }

    result = window_flush(volume);
    if (result == FAT12_OK && volume->device.sync != NULL && !volume->device.sync(volume->device.context)) {
        result = FAT12_IO_ERROR;
    }
    return result;
}

fat12_result_t fat12_unmount(fat12_volume_t *volume) {
    fat12_result_t result = fat12_sync(volume);

    volume->mounted = false;
    return result;
}

/* ------------------------------------------------------------------------- */
/* Files                                                                     */
/* ------------------------------------------------------------------------- */

static bool flags_valid(uint8_t flags) {
    bool writes = (flags & FAT12_WRITE) != 0;

    return (flags & (FAT12_READ | FAT12_WRITE)) != 0
           && (writes || (flags & (FAT12_CREATE | FAT12_TRUNCATE | FAT12_APPEND)) == 0);
}

static void file_begin(fat12_file_t *file, fat12_volume_t *v, entry_ref_t ref, const uint8_t *entry, uint8_t flags) {
    memset(file, 0, sizeof(*file));
    file->volume = v;
    file->entry_lba = ref.lba;
    file->entry_offset = ref.offset;
    file->first_cluster = entry_cluster(entry);
    file->size = get32(entry + DIR_SIZE);
    file->flags = flags;
    file->open = true;
}

static fat12_result_t update_entry(fat12_file_t *file);

/* The entry stops pointing at the clusters before they are freed (see the
 * top of the file) */
static fat12_result_t truncate_file(fat12_file_t *file) {
    uint16_t cluster = file->first_cluster;
    fat12_result_t result;

    file->first_cluster = 0;
    file->size = 0;

    result = update_entry(file);
    if (result == FAT12_OK) {
        result = window_flush(file->volume);
    }
    return result == FAT12_OK ? free_chain(file->volume, cluster) : result;
}

static fat12_result_t open_existing(fat12_volume_t *v, fat12_file_t *file, found_t *found, uint8_t flags) {
    uint8_t *entry = entry_at(v, found->ref);

    if (entry == NULL) {
        return FAT12_IO_ERROR;
    }
    if (entry_is_directory(entry)) {
        return FAT12_IS_A_DIRECTORY;
    }
    if ((flags & FAT12_WRITE) && (entry[DIR_ATTR] & FAT12_ATTR_READ_ONLY)) {
        return FAT12_DENIED;
    }

    file_begin(file, v, found->ref, entry, flags);

    return (flags & FAT12_TRUNCATE) ? truncate_file(file) : FAT12_OK;
}

static fat12_result_t open_new(fat12_volume_t *v, fat12_file_t *file, const path_t *path, uint8_t flags) {
    entry_ref_t slot;
    uint8_t *entry;
    fat12_result_t result = dir_free_slot(v, path->dir_cluster, &slot);

    if (result != FAT12_OK) {
        return result;
    }

    entry = entry_at(v, slot);
    if (entry == NULL) {
        return FAT12_IO_ERROR;
    }
    entry_fill(entry, path->name, FAT12_ATTR_ARCHIVE, 0, now(v));
    window_changed(v);

    file_begin(file, v, slot, entry, flags);
    return FAT12_OK;
}

fat12_result_t fat12_open(fat12_volume_t *volume, fat12_file_t *file, const char *path, uint8_t flags) {
    path_t where;
    found_t found;
    fat12_result_t result;

    file->open = false;

    if (!volume->mounted || !flags_valid(flags)) {
        return FAT12_INVALID;
    }

    result = resolve(volume, path, &where);
    if (result != FAT12_OK) {
        return result;
    }
    if (where.root) {
        return FAT12_IS_A_DIRECTORY;
    }

    result = dir_find(volume, where.dir_cluster, where.name, &found);
    if (result == FAT12_OK) {
        result = open_existing(volume, file, &found, flags);
    } else if (result == FAT12_NOT_FOUND && (flags & FAT12_CREATE)) {
        result = open_new(volume, file, &where, flags);
    }

    if (result != FAT12_OK) {
        file->open = false;
        return result;
    }

    file->position = (flags & FAT12_APPEND) ? file->size : 0;
    return FAT12_OK;
}

/* Find, or with extend make, the cluster holding file->position */
static fat12_result_t file_locate(fat12_file_t *file, bool extend) {
    fat12_volume_t *v = file->volume;
    uint32_t target = file->position / cluster_bytes(v);
    fat12_result_t result;

    if (file->first_cluster == 0) {
        if (!extend) {
            return FAT12_CORRUPT;
        }
        result = allocate_cluster(v, 0, &file->first_cluster);
        file->entry_dirty = true;
        file->cluster = 0;
        if (result != FAT12_OK) {
            file->first_cluster = 0;
            return result;
        }
    }

    if (file->cluster == 0 || target < file->cluster_index) {
        file->cluster = file->first_cluster;
        file->cluster_index = 0;
    }

    while (file->cluster_index < target) {
        uint16_t next;
        bool end;

        result = fat_next(v, file->cluster, &next, &end);
        if (result == FAT12_OK && end) {
            result = extend ? allocate_cluster(v, file->cluster, &next) : FAT12_CORRUPT;
        }
        if (result != FAT12_OK) {
            return result;
        }
        file->cluster = next;
        file->cluster_index++;
    }

    return FAT12_OK;
}

static uint32_t position_lba(const fat12_file_t *file) {
    uint32_t in_cluster = file->position % cluster_bytes(file->volume);

    return cluster_lba(file->volume, file->cluster) + in_cluster / FAT12_BLOCK_SIZE;
}

static bool file_usable(const fat12_file_t *file, uint8_t needed) {
    return file->open && file->volume->mounted && (file->flags & needed) != 0;
}

fat12_result_t fat12_read(fat12_file_t *file, void *buf, uint32_t len, uint32_t *read) {
    uint8_t *out = buf;
    fat12_result_t result = FAT12_OK;

    *read = 0;
    if (!file_usable(file, FAT12_READ)) {
        return file->open ? FAT12_DENIED : FAT12_INVALID;
    }

    len = min_u32(len, file->size - file->position);

    while (*read < len) {
        uint32_t offset = file->position % FAT12_BLOCK_SIZE;
        uint32_t chunk = min_u32(len - *read, FAT12_BLOCK_SIZE - offset);

        result = file_locate(file, false);
        if (result == FAT12_OK) {
            result = window_load(file->volume, position_lba(file));
        }
        if (result != FAT12_OK) {
            break;
        }

        memcpy(out + *read, file->volume->window + offset, chunk);
        *read += chunk;
        file->position += chunk;
    }

    return result;
}

/* A whole block is claimed, not read first */
static fat12_result_t write_chunk(fat12_file_t *file, const uint8_t *data, uint32_t offset, uint32_t chunk) {
    fat12_volume_t *v = file->volume;
    fat12_result_t result = file_locate(file, true);

    if (result != FAT12_OK) {
        return result;
    }

    if (offset == 0 && chunk == FAT12_BLOCK_SIZE) {
        result = window_claim(v, position_lba(file));
    } else {
        result = window_load(v, position_lba(file));
    }
    if (result != FAT12_OK) {
        return result;
    }

    memcpy(v->window + offset, data, chunk);
    window_changed(v);
    return FAT12_OK;
}

fat12_result_t fat12_write(fat12_file_t *file, const void *data, uint32_t len, uint32_t *written) {
    const uint8_t *in = data;
    fat12_result_t result = FAT12_OK;

    *written = 0;
    if (!file_usable(file, FAT12_WRITE)) {
        return file->open ? FAT12_DENIED : FAT12_INVALID;
    }

    if (file->flags & FAT12_APPEND) {
        file->position = file->size;
    }

    while (*written < len) {
        uint32_t offset = file->position % FAT12_BLOCK_SIZE;
        uint32_t chunk = min_u32(len - *written, FAT12_BLOCK_SIZE - offset);

        result = write_chunk(file, in + *written, offset, chunk);
        if (result != FAT12_OK) {
            break;
        }

        *written += chunk;
        file->position += chunk;
        if (file->position > file->size) {
            file->size = file->position;
        }
        file->entry_dirty = true;
    }

    return result;
}

fat12_result_t fat12_seek(fat12_file_t *file, uint32_t offset) {
    if (!file->open || offset > file->size) {
        return FAT12_INVALID;
    }

    file->position = offset;
    return FAT12_OK;
}

uint32_t fat12_tell(const fat12_file_t *file) {
    return file->position;
}

uint32_t fat12_size(const fat12_file_t *file) {
    return file->size;
}

static fat12_result_t update_entry(fat12_file_t *file);

/* The cluster holding the last byte kept by a cut at file->position */
static fat12_result_t locate_last_kept(fat12_file_t *file) {
    fat12_result_t result;

    file->position--;
    result = file_locate(file, false);
    file->position++;
    return result;
}

/* The entry takes the new size before the clusters past it are freed (see
 * the top of the file) */
static fat12_result_t cut_chain(fat12_file_t *file) {
    fat12_volume_t *v = file->volume;
    uint16_t next = 0;
    bool end = true;
    fat12_result_t result = locate_last_kept(file);

    if (result == FAT12_OK) {
        result = fat_next(v, file->cluster, &next, &end);
    }
    if (result != FAT12_OK) {
        return result;
    }

    file->size = file->position;
    result = update_entry(file);
    if (result == FAT12_OK) {
        result = window_flush(v);
    }
    if (result != FAT12_OK || end) {
        return result;
    }

    result = fat_set(v, file->cluster, FAT_END);
    return result == FAT12_OK ? free_chain(v, next) : result;
}

fat12_result_t fat12_truncate(fat12_file_t *file) {
    fat12_result_t result;

    if (!file_usable(file, FAT12_WRITE)) {
        return file->open ? FAT12_DENIED : FAT12_INVALID;
    }
    if (file->position >= file->size) {
        return FAT12_OK;
    }

    if (file->position == 0) {
        file->cluster = 0;
        result = truncate_file(file);
    } else {
        result = cut_chain(file);
    }
    return result == FAT12_OK ? fat12_sync(file->volume) : result;
}

static fat12_result_t update_entry(fat12_file_t *file) {
    fat12_volume_t *v = file->volume;
    entry_ref_t ref = { .lba = file->entry_lba, .offset = file->entry_offset };
    uint8_t *entry = entry_at(v, ref);

    if (entry == NULL) {
        return FAT12_IO_ERROR;
    }

    put16(entry + DIR_CLUSTER, file->first_cluster);
    put32(entry + DIR_SIZE, file->size);
    stamp_written(entry, now(v));
    entry[DIR_ATTR] |= FAT12_ATTR_ARCHIVE;
    window_changed(v);
    file->entry_dirty = false;
    return FAT12_OK;
}

fat12_result_t fat12_file_sync(fat12_file_t *file) {
    fat12_result_t result = FAT12_OK;

    if (!file->open || !file->volume->mounted) {
        return FAT12_INVALID;
    }

    if (file->entry_dirty) {
        result = update_entry(file);
    }
    if (result == FAT12_OK) {
        result = fat12_sync(file->volume);
    }
    return result;
}

fat12_result_t fat12_close(fat12_file_t *file) {
    fat12_result_t result = fat12_file_sync(file);

    file->open = false;
    return result;
}

/* ------------------------------------------------------------------------- */
/* Remove and rename                                                         */
/* ------------------------------------------------------------------------- */

/* Find the last component of path, which must exist */
static fat12_result_t find_path(fat12_volume_t *v, const char *path, path_t *where, found_t *found) {
    fat12_result_t result;

    if (!v->mounted) {
        return FAT12_INVALID;
    }

    result = resolve(v, path, where);
    if (result == FAT12_OK && where->root) {
        return FAT12_INVALID;
    }
    return result == FAT12_OK ? dir_find(v, where->dir_cluster, where->name, found) : result;
}

/* The entry goes before its clusters (see the top of the file) */
static fat12_result_t remove_entry(fat12_volume_t *v, const path_t *where, const found_t *found, uint16_t cluster) {
    fat12_result_t result = dir_delete(v, where->dir_cluster, found->long_name_start, found->index);

    if (result == FAT12_OK) {
        result = window_flush(v);
    }
    return result == FAT12_OK ? free_chain(v, cluster) : result;
}

fat12_result_t fat12_remove(fat12_volume_t *volume, const char *path) {
    path_t where;
    found_t found;
    uint8_t *entry;
    fat12_result_t result = find_path(volume, path, &where, &found);

    if (result != FAT12_OK) {
        return result;
    }

    entry = entry_at(volume, found.ref);
    if (entry == NULL) {
        return FAT12_IO_ERROR;
    }
    if (entry_is_directory(entry)) {
        return FAT12_IS_A_DIRECTORY;
    }
    if (entry[DIR_ATTR] & FAT12_ATTR_READ_ONLY) {
        return FAT12_DENIED;
    }

    result = remove_entry(volume, &where, &found, entry_cluster(entry));
    return result == FAT12_OK ? fat12_sync(volume) : result;
}

/* Same directory: the name changes in place, and long-name entries go */
static fat12_result_t rename_in_place(fat12_volume_t *v, const path_t *to, const path_t *from, const found_t *found) {
    uint8_t *entry = entry_at(v, found->ref);
    fat12_result_t result;

    if (entry == NULL) {
        return FAT12_IO_ERROR;
    }
    memcpy(entry, to->name, NAME_LENGTH);
    window_changed(v);

    result = FAT12_OK;
    if (found->long_name_start < found->index) {
        result = dir_delete(v, from->dir_cluster, found->long_name_start, found->index - 1);
    }
    return result;
}

/* Another directory: a copy of the entry there, then the old one goes */
static fat12_result_t move_file(fat12_volume_t *v, const path_t *to, const path_t *from, const found_t *found) {
    uint8_t copy[ENTRY_SIZE];
    uint8_t *entry = entry_at(v, found->ref);
    entry_ref_t slot;
    fat12_result_t result;

    if (entry == NULL) {
        return FAT12_IO_ERROR;
    }
    memcpy(copy, entry, ENTRY_SIZE);
    memcpy(copy, to->name, NAME_LENGTH);

    result = dir_free_slot(v, to->dir_cluster, &slot);
    if (result != FAT12_OK) {
        return result;
    }

    entry = entry_at(v, slot);
    if (entry == NULL) {
        return FAT12_IO_ERROR;
    }
    memcpy(entry, copy, ENTRY_SIZE);
    window_changed(v);

    return dir_delete(v, from->dir_cluster, found->long_name_start, found->index);
}

fat12_result_t fat12_rename(fat12_volume_t *volume, const char *from, const char *to) {
    path_t source;
    path_t target;
    found_t found;
    found_t existing;
    bool directory;
    uint8_t *entry;
    fat12_result_t result = find_path(volume, from, &source, &found);

    if (result != FAT12_OK) {
        return result;
    }
    if (source.name[0] == '.') {
        return FAT12_INVALID;               /* "." and ".." belong to the directory */
    }

    entry = entry_at(volume, found.ref);
    if (entry == NULL) {
        return FAT12_IO_ERROR;
    }
    directory = entry_is_directory(entry);

    result = resolve(volume, to, &target);
    if (result != FAT12_OK) {
        return result;
    }
    if (target.root || target.name[0] == '.') {
        return FAT12_INVALID;
    }

    result = dir_find(volume, target.dir_cluster, target.name, &existing);
    if (result != FAT12_NOT_FOUND) {
        return result == FAT12_OK ? FAT12_EXISTS : result;
    }

    if (target.dir_cluster == source.dir_cluster) {
        result = rename_in_place(volume, &target, &source, &found);
    } else if (directory) {
        return FAT12_INVALID;
    } else {
        result = move_file(volume, &target, &source, &found);
    }

    return result == FAT12_OK ? fat12_sync(volume) : result;
}

/* ------------------------------------------------------------------------- */
/* Directories                                                               */
/* ------------------------------------------------------------------------- */

/* "." and ".." in a new directory's first block; the rest is zero */
static fat12_result_t write_dot_entries(fat12_volume_t *v, uint16_t cluster, uint16_t parent, fat12_time_t time) {
    fat12_result_t result = zero_cluster(v, cluster);

    if (result == FAT12_OK) {
        result = window_load(v, cluster_lba(v, cluster));
    }
    if (result != FAT12_OK) {
        return result;
    }

    entry_fill(v->window, dot_name, FAT12_ATTR_DIRECTORY, cluster, time);
    entry_fill(v->window + ENTRY_SIZE, dotdot_name, FAT12_ATTR_DIRECTORY, parent, time);
    window_changed(v);
    return window_flush(v);
}

static fat12_result_t add_directory_entry(fat12_volume_t *v, const path_t *where, uint16_t cluster,
                                          fat12_time_t time) {
    entry_ref_t slot;
    uint8_t *entry;
    fat12_result_t result = dir_free_slot(v, where->dir_cluster, &slot);

    if (result != FAT12_OK) {
        return result;
    }

    entry = entry_at(v, slot);
    if (entry == NULL) {
        return FAT12_IO_ERROR;
    }
    entry_fill(entry, where->name, FAT12_ATTR_DIRECTORY, cluster, time);
    window_changed(v);
    return FAT12_OK;
}

fat12_result_t fat12_mkdir(fat12_volume_t *volume, const char *path) {
    path_t where;
    found_t found;
    uint16_t cluster = 0;
    fat12_time_t time = now(volume);
    fat12_result_t result;

    if (!volume->mounted) {
        return FAT12_INVALID;
    }

    result = resolve(volume, path, &where);
    if (result != FAT12_OK) {
        return result;
    }
    if (where.root || where.name[0] == '.') {
        return FAT12_EXISTS;
    }

    result = dir_find(volume, where.dir_cluster, where.name, &found);
    if (result != FAT12_NOT_FOUND) {
        return result == FAT12_OK ? FAT12_EXISTS : result;
    }

    result = allocate_cluster(volume, 0, &cluster);
    if (result == FAT12_OK) {
        result = write_dot_entries(volume, cluster, where.dir_cluster, time);
    }
    if (result == FAT12_OK) {
        result = add_directory_entry(volume, &where, cluster, time);
    }
    if (result != FAT12_OK) {
        free_chain(volume, cluster);
        return result;
    }

    return fat12_sync(volume);
}

fat12_result_t fat12_rmdir(fat12_volume_t *volume, const char *path) {
    path_t where;
    found_t found;
    uint8_t *entry;
    uint16_t cluster;
    bool empty;
    fat12_result_t result = find_path(volume, path, &where, &found);

    if (result != FAT12_OK) {
        return result;
    }
    if (where.name[0] == '.') {
        return FAT12_INVALID;
    }

    entry = entry_at(volume, found.ref);
    if (entry == NULL) {
        return FAT12_IO_ERROR;
    }
    if (!entry_is_directory(entry)) {
        return FAT12_NOT_A_DIRECTORY;
    }
    cluster = entry_cluster(entry);

    result = dir_is_empty(volume, cluster, &empty);
    if (result == FAT12_OK && !empty) {
        result = FAT12_NOT_EMPTY;
    }
    if (result == FAT12_OK) {
        result = remove_entry(volume, &where, &found, cluster);
    }
    return result == FAT12_OK ? fat12_sync(volume) : result;
}

fat12_result_t fat12_stat(fat12_volume_t *volume, const char *path, fat12_info_t *info) {
    path_t where;
    found_t found;
    uint8_t *entry;
    fat12_result_t result;

    if (!volume->mounted) {
        return FAT12_INVALID;
    }

    result = resolve(volume, path, &where);
    if (result != FAT12_OK) {
        return result;
    }

    if (where.root) {
        memset(info, 0, sizeof(*info));
        info->name[0] = '/';
        info->attributes = FAT12_ATTR_DIRECTORY;
        info->directory = true;
        return FAT12_OK;
    }

    result = dir_find(volume, where.dir_cluster, where.name, &found);
    if (result != FAT12_OK) {
        return result;
    }

    entry = entry_at(volume, found.ref);
    if (entry == NULL) {
        return FAT12_IO_ERROR;
    }
    entry_to_info(entry, info);
    return FAT12_OK;
}

fat12_result_t fat12_opendir(fat12_volume_t *volume, fat12_dir_t *dir, const char *path) {
    path_t where;
    uint16_t cluster = 0;
    fat12_result_t result;

    if (!volume->mounted) {
        return FAT12_INVALID;
    }

    result = resolve(volume, path, &where);
    if (result == FAT12_OK && !where.root) {
        cluster = where.dir_cluster;
        result = enter_directory(volume, &cluster, where.name);
    }
    if (result != FAT12_OK) {
        return result;
    }

    dir_begin(dir, volume, cluster);
    return FAT12_OK;
}

fat12_result_t fat12_readdir(fat12_dir_t *dir, fat12_info_t *info) {
    fat12_volume_t *v = dir->volume;

    if (v == NULL || !v->mounted) {
        return FAT12_INVALID;
    }

    for (;;) {
        entry_ref_t ref;
        bool beyond;
        uint8_t *entry;
        fat12_result_t result = dir_ref(dir, dir->index, &ref, &beyond);

        if (result != FAT12_OK) {
            return result;
        }
        if (beyond) {
            return FAT12_END;
        }

        entry = entry_at(v, ref);
        if (entry == NULL) {
            return FAT12_IO_ERROR;
        }
        if (entry[0] == NAME_END) {
            return FAT12_END;
        }

        dir->index++;
        if (entry_is_skipped(entry) || entry[0] == '.') {
            continue;
        }

        entry_to_info(entry, info);
        return FAT12_OK;
    }
}

/* ------------------------------------------------------------------------- */
/* Volume                                                                    */
/* ------------------------------------------------------------------------- */

fat12_result_t fat12_free_bytes(fat12_volume_t *volume, uint32_t *bytes) {
    uint32_t free_clusters = 0;

    *bytes = 0;
    if (!volume->mounted) {
        return FAT12_INVALID;
    }

    for (uint32_t cluster = FIRST_CLUSTER; cluster < volume->cluster_count + FIRST_CLUSTER; cluster++) {
        uint16_t value;
        fat12_result_t result = fat_get(volume, (uint16_t) cluster, &value);

        if (result != FAT12_OK) {
            return result;
        }
        if (value == FAT_FREE) {
            free_clusters++;
        }
    }

    *bytes = free_clusters * cluster_bytes(volume);
    return FAT12_OK;
}

/* Copies an 11-character label without its trailing spaces */
static void copy_label(char *dest, const uint8_t *src) {
    size_t len = NAME_LENGTH;

    while (len > 0 && src[len - 1] == ' ') {
        len--;
    }
    memcpy(dest, src, len);
    dest[len] = '\0';
}

static bool entry_is_label(const uint8_t *entry) {
    return entry[0] != NAME_DELETED && !entry_is_long_name(entry) && (entry[DIR_ATTR] & ATTR_VOLUME_ID);
}

/* The label entry in the root directory, which DOS treats as the label */
static fat12_result_t find_root_label(fat12_volume_t *v, char *label, bool *found) {
    *found = false;

    for (uint32_t index = 0; index < v->root_entries; index++) {
        uint32_t lba = v->root_lba + index / ENTRIES_PER_BLOCK;
        const uint8_t *entry;
        fat12_result_t result = window_load(v, lba);

        if (result != FAT12_OK) {
            return result;
        }
        entry = v->window + (index % ENTRIES_PER_BLOCK) * ENTRY_SIZE;
        if (entry[0] == NAME_END) {
            return FAT12_OK;
        }
        if (entry_is_label(entry)) {
            copy_label(label, entry);
            *found = true;
            return FAT12_OK;
        }
    }
    return FAT12_OK;
}

/* Serial number, and the label as a fallback, from the extended boot record */
static fat12_result_t read_boot_label(fat12_volume_t *v, char *label, bool want_label, uint32_t *serial) {
    fat12_result_t result = window_load(v, 0);

    if (result != FAT12_OK) {
        return result;
    }
    if (v->window[38] != 0x29) {
        return FAT12_OK;
    }
    *serial = get32(v->window + 39);
    if (want_label && memcmp(v->window + 43, "NO NAME    ", NAME_LENGTH) != 0) {
        copy_label(label, v->window + 43);
    }
    return FAT12_OK;
}

fat12_result_t fat12_volume_label(fat12_volume_t *volume, char label[FAT12_LABEL_SIZE], uint32_t *serial) {
    bool found;
    fat12_result_t result;

    label[0] = '\0';
    *serial = 0;
    if (!volume->mounted) {
        return FAT12_INVALID;
    }

    result = find_root_label(volume, label, &found);
    if (result != FAT12_OK) {
        return result;
    }
    return read_boot_label(volume, label, !found, serial);
}

fat12_time_t fat12_timestamp(unsigned year, unsigned month, unsigned day, unsigned hour, unsigned minute,
                             unsigned second) {
    uint32_t date = ((uint32_t) (year - 1980u) << 9) | ((uint32_t) month << 5) | day;
    uint32_t time = ((uint32_t) hour << 11) | ((uint32_t) minute << 5) | (second / 2u);

    return (date << 16) | time;
}

const char *fat12_result_string(fat12_result_t result) {
    static const char *const text[] = {
        [FAT12_OK] = "ok",
        [FAT12_END] = "end of directory",
        [FAT12_NOT_FOUND] = "not found",
        [FAT12_EXISTS] = "already exists",
        [FAT12_NOT_A_DIRECTORY] = "not a directory",
        [FAT12_IS_A_DIRECTORY] = "is a directory",
        [FAT12_NOT_EMPTY] = "directory not empty",
        [FAT12_DISK_FULL] = "disk full",
        [FAT12_DIRECTORY_FULL] = "root directory full",
        [FAT12_BAD_NAME] = "not an 8.3 name",
        [FAT12_DENIED] = "denied",
        [FAT12_INVALID] = "invalid",
        [FAT12_IO_ERROR] = "I/O error",
        [FAT12_NOT_FAT12] = "not FAT12",
        [FAT12_CORRUPT] = "file system corrupt",
    };

    return (unsigned) result < sizeof text / sizeof text[0] ? text[result] : "unknown";
}
