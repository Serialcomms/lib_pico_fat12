/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * A block device in RAM for the host tests, loaded from and saved to image
 * files, with write failures to inject.
 */

#ifndef RAM_DEVICE_H
#define RAM_DEVICE_H

#include <stdbool.h>
#include <stdint.h>

#include "fat12/fat12.h"

#define RAM_DEVICE_MAX_BYTES    (32u * 1024u * 1024u)

typedef struct {
    uint8_t *bytes;
    uint32_t block_count;
    uint32_t reads;
    uint32_t writes;
    uint32_t syncs;
    int32_t writes_before_failure;      /* -1: never fail */
    bool read_failure;
} ram_device_t;

bool ram_device_load(ram_device_t *ram, const char *path);
bool ram_device_save(const ram_device_t *ram, const char *path);
void ram_device_copy(ram_device_t *to, const ram_device_t *from);
void ram_device_free(ram_device_t *ram);

/* The fat12_device_t that reads and writes it */
fat12_device_t ram_device(ram_device_t *ram);

#endif /* RAM_DEVICE_H */
