/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * The POSIX layer's lock, on a pico_sync mutex
 *
 * FAT12_POSIX_MULTICORE 1 lets both cores use the C library's file
 * functions. The library underneath has no lock of its own: fat12_*()
 * calls made directly are still for one core at a time.
 */

#include "posix_internal.h"

#if FAT12_POSIX_MULTICORE

#include "pico/mutex.h"

auto_init_mutex(fat12_posix_mutex);

void posix_lock(void) {
    mutex_enter_blocking(&fat12_posix_mutex);
}

void posix_unlock(void) {
    mutex_exit(&fat12_posix_mutex);
}

#else

void posix_lock(void) {
}

void posix_unlock(void) {
}

#endif /* FAT12_POSIX_MULTICORE */
