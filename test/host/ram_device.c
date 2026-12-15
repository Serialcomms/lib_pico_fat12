/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * A block device in RAM for the host tests; see ram_device.h.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ram_device.h"

bool ram_device_load(ram_device_t *ram, const char *path) {
    FILE *f = fopen(path, "rb");
    long size;

    memset(ram, 0, sizeof(*ram));
    ram->writes_before_failure = -1;

    if (f == NULL) {
        return false;
    }

    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (size <= 0 || size > (long) RAM_DEVICE_MAX_BYTES || size % FAT12_BLOCK_SIZE != 0) {
        fclose(f);
        return false;
    }

    ram->bytes = malloc((size_t) size);
    ram->block_count = (uint32_t) size / FAT12_BLOCK_SIZE;

    if (ram->bytes == NULL || fread(ram->bytes, 1, (size_t) size, f) != (size_t) size) {
        fclose(f);
        return false;
    }

    fclose(f);
    return true;
}

bool ram_device_save(const ram_device_t *ram, const char *path) {
    FILE *f = fopen(path, "wb");
    size_t size = (size_t) ram->block_count * FAT12_BLOCK_SIZE;
    bool ok;

    if (f == NULL) {
        return false;
    }

    ok = fwrite(ram->bytes, 1, size, f) == size;
    return fclose(f) == 0 && ok;
}

void ram_device_copy(ram_device_t *to, const ram_device_t *from) {
    size_t size = (size_t) from->block_count * FAT12_BLOCK_SIZE;

    *to = *from;
    to->bytes = malloc(size);
    memcpy(to->bytes, from->bytes, size);
    to->reads = to->writes = to->syncs = 0;
    to->writes_before_failure = -1;
    to->read_failure = false;
}

void ram_device_free(ram_device_t *ram) {
    free(ram->bytes);
    ram->bytes = NULL;
}

static bool ram_read(void *context, uint32_t lba, uint8_t *buf) {
    ram_device_t *ram = context;

    ram->reads++;
    if (ram->read_failure || lba >= ram->block_count) {
        return false;
    }

    memcpy(buf, ram->bytes + (size_t) lba * FAT12_BLOCK_SIZE, FAT12_BLOCK_SIZE);
    return true;
}

static bool ram_write(void *context, uint32_t lba, const uint8_t *data) {
    ram_device_t *ram = context;

    if (ram->writes_before_failure == 0 || lba >= ram->block_count) {
        return false;
    }
    if (ram->writes_before_failure > 0) {
        ram->writes_before_failure--;
    }

    ram->writes++;
    memcpy(ram->bytes + (size_t) lba * FAT12_BLOCK_SIZE, data, FAT12_BLOCK_SIZE);
    return true;
}

static bool ram_sync(void *context) {
    ram_device_t *ram = context;

    ram->syncs++;
    return true;
}

fat12_device_t ram_device(ram_device_t *ram) {
    fat12_device_t device = {
        .read = ram_read,
        .write = ram_write,
        .sync = ram_sync,
        .context = ram,
        .block_count = ram->block_count,
    };

    return device;
}
