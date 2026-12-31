/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * POSIX layer: file descriptor system calls for newlib: open, close,
 * read, write, lseek, fstat, isatty, plus fsync, ftruncate and truncate.
 *
 * These replace the SDK's weak stubs (pico_clib_interface), so open(),
 * fopen(), fread(), fprintf() and the rest work on the volume. Descriptors
 * 0, 1 and 2 still go to the console.
 *
 * open() flags, after the Open Group specification of open():
 *   O_RDONLY, O_WRONLY, O_RDWR   access mode (any other value: EINVAL)
 *   O_CREAT                      create the file if it does not exist
 *   O_EXCL                       with O_CREAT: fail with EEXIST if it does
 *   O_TRUNC                      with write access: truncate to 0 bytes
 *   O_APPEND                     every write goes to the end of the file
 *   O_SYNC, O_DSYNC, O_RSYNC     each write reaches the device before it returns
 *   O_NONBLOCK, O_NOCTTY         no effect on regular files
 *   O_DIRECTORY                  ENOTDIR for a file, EISDIR for a directory:
 *                                directories are opened with opendir()
 * A file descriptor cannot be had on a file that another descriptor is
 * writing, nor for writing on a file that another has open: EBUSY.
 * POSIX leaves O_EXCL without O_CREAT, and O_TRUNC with O_RDONLY, undefined;
 * here they have no effect.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "posix_internal.h"
#include "posix_stdio.h"

#define STDIN_FD 0

/* Older newlib defines O_DSYNC and O_RSYNC only for Cygwin. Newer newlib
 * defines both as O_SYNC on every target, so do the same here. */
#ifndef O_DSYNC
#define O_DSYNC O_SYNC
#endif
#ifndef O_RSYNC
#define O_RSYNC O_SYNC
#endif

/* An open file. lseek() may go past the end, where the library's own
 * position cannot: the offset is then kept here, and the gap is filled
 * with zeros by the next write.
 *
 * The library keeps a file's size and first cluster in each handle, so
 * two handles on one file would overwrite each other's. Readers may
 * share a file; a writer has it alone (EBUSY). */
typedef struct {
    fat12_file_t file;
    bool open;
    bool readable;
    bool writable;
    bool appending;
    bool synchronous;
    bool past_end;
    uint32_t offset_past_end;
} posix_file_t;

static posix_file_t files[FAT12_POSIX_MAX_FILES];

/* ---- descriptors ---- */

static posix_file_t *file_of(int fd) {
    int index = fd - STDIO_FD_COUNT;
    if (index < 0 || index >= FAT12_POSIX_MAX_FILES || !files[index].open) {
        errno = EBADF;
        return NULL;
    }
    return &files[index];
}

static int descriptor_of(const posix_file_t *slot) {
    return (int) (slot - files) + STDIO_FD_COUNT;
}

static posix_file_t *free_slot(void) {
    for (int i = 0; i < FAT12_POSIX_MAX_FILES; i++) {
        if (!files[i].open) {
            return &files[i];
        }
    }
    errno = EMFILE;
    return NULL;
}

/* ---- open() flags ---- */

static bool access_mode_valid(int oflag) {
    int mode = oflag & O_ACCMODE;
    return mode == O_RDONLY || mode == O_WRONLY || mode == O_RDWR;
}

static bool wants_read(int oflag) {
    return (oflag & O_ACCMODE) != O_WRONLY;
}

static bool wants_write(int oflag) {
    return (oflag & O_ACCMODE) != O_RDONLY;
}

static uint8_t library_flags(int oflag) {
    uint8_t flags = 0;
    flags |= wants_read(oflag) ? FAT12_READ : 0;
    if (!wants_write(oflag)) {
        return flags;
    }
    flags |= FAT12_WRITE;
    flags |= (oflag & O_CREAT) ? FAT12_CREATE : 0;
    flags |= (oflag & O_TRUNC) ? FAT12_TRUNCATE : 0;
    flags |= (oflag & O_APPEND) ? FAT12_APPEND : 0;
    return flags;
}

/* ---- which file a descriptor has open ---- */

static bool same_file(const fat12_file_t *a, const fat12_file_t *b) {
    return a->volume == b->volume && a->entry_lba == b->entry_lba && a->entry_offset == b->entry_offset;
}

/* The slot that has this file open, after `after` (NULL: from the first) */
static posix_file_t *next_slot_with(const fat12_file_t *file, posix_file_t *after) {
    for (posix_file_t *slot = after != NULL ? after + 1 : files; slot < files + FAT12_POSIX_MAX_FILES; slot++) {
        if (slot->open && same_file(&slot->file, file)) {
            return slot;
        }
    }
    return NULL;
}

static bool open_elsewhere(const fat12_file_t *file, bool writers_only) {
    for (posix_file_t *slot = next_slot_with(file, NULL); slot != NULL; slot = next_slot_with(file, slot)) {
        if (slot->writable || !writers_only) {
            return true;
        }
    }
    return false;
}

/* A handle opened to read is only looked at: there is nothing to close */
bool posix_file_is_open(fat12_volume_t *volume, const char *whole_path) {
    fat12_file_t probe;

    return fat12_open(volume, &probe, whole_path, FAT12_READ) == FAT12_OK && open_elsewhere(&probe, false);
}

/* ---- open ---- */

/* The errno for opening a path that is there already, or 0 */
static int refusal_of_existing(const fat12_file_t *probe, int oflag) {
    if ((oflag & O_CREAT) && (oflag & O_EXCL)) {
        return EEXIST;
    }
    if (oflag & O_DIRECTORY) {
        return ENOTDIR;
    }
    return open_elsewhere(probe, !wants_write(oflag)) ? EBUSY : 0;
}

static int refusal_of_directory(int oflag) {
    return ((oflag & O_CREAT) && (oflag & O_EXCL)) ? EEXIST : EISDIR;
}

/* O_CREAT with O_RDONLY: the library creates only for a writer, so the
 * file is made, closed, and then opened for reading */
static fat12_result_t create_empty(fat12_volume_t *volume, posix_file_t *slot, const char *path) {
    fat12_result_t result = fat12_open(volume, &slot->file, path, FAT12_WRITE | FAT12_CREATE);

    return result == FAT12_OK ? fat12_close(&slot->file) : result;
}

/* The path is looked at before it is opened: O_TRUNC must not empty a
 * file that turns out to be open elsewhere. An errno, or 0. */
static int prepare_open(fat12_volume_t *volume, posix_file_t *slot, const char *path, int oflag) {
    fat12_file_t probe;
    fat12_result_t found = fat12_open(volume, &probe, path, FAT12_READ);

    if (found == FAT12_OK) {
        return refusal_of_existing(&probe, oflag);
    }
    if (found == FAT12_IS_A_DIRECTORY) {
        return refusal_of_directory(oflag);
    }
    if (found == FAT12_NOT_FOUND && (oflag & O_CREAT) && !(oflag & O_DIRECTORY) && !wants_write(oflag)) {
        return posix_errno(create_empty(volume, slot, path));
    }
    if (found == FAT12_NOT_FOUND && (oflag & O_CREAT) && !(oflag & O_DIRECTORY)) {
        return 0;
    }
    return posix_errno(found);
}

static void remember_open(posix_file_t *slot, int oflag) {
    slot->open = true;
    slot->readable = wants_read(oflag);
    slot->writable = wants_write(oflag);
    slot->appending = wants_write(oflag) && (oflag & O_APPEND);
    slot->synchronous = (oflag & (O_SYNC | O_DSYNC | O_RSYNC)) != 0;
    slot->past_end = false;
}

static int open_slot(fat12_volume_t *volume, posix_file_t *slot, const char *whole, int oflag) {
    int refusal = prepare_open(volume, slot, whole, oflag);
    fat12_result_t result;

    if (refusal != 0) {
        return posix_fail_errno(refusal);
    }
    result = fat12_open(volume, &slot->file, whole, library_flags(oflag));
    if (result == FAT12_OK) {
        result = fat12_seek(&slot->file, 0);        /* POSIX: the offset starts at 0, O_APPEND or not */
    }
    if (result != FAT12_OK) {
        return posix_fail(result);
    }
    remember_open(slot, oflag);
    return descriptor_of(slot);
}

static int open_locked(const char *path, int oflag) {
    fat12_volume_t *volume = posix_volume();
    const char *whole = volume != NULL ? posix_path(path, POSIX_PATH_FIRST) : NULL;
    posix_file_t *slot;

    if (whole == NULL) {
        return -1;
    }
    if (!access_mode_valid(oflag)) {
        return posix_fail_errno(EINVAL);
    }
    slot = free_slot();
    return slot != NULL ? open_slot(volume, slot, whole, oflag) : -1;
}

int _open(const char *path, int oflag, ...) {
    int fd;
    posix_lock();
    fd = open_locked(path, oflag);
    posix_unlock();
    return fd;
}

/* ---- close ---- */

static int close_locked(int fd) {
    posix_file_t *slot = file_of(fd);
    fat12_result_t result;
    if (slot == NULL) {
        return -1;
    }
    result = fat12_close(&slot->file);
    slot->open = false;
    return result == FAT12_OK ? 0 : posix_fail(result);
}

int _close(int fd) {
    int result;
    if (is_stdio_fd(fd)) {
        return 0;
    }
    posix_lock();
    result = close_locked(fd);
    posix_unlock();
    return result;
}

bool posix_close_all_files(void) {
    bool all_closed = true;
    for (int i = 0; i < FAT12_POSIX_MAX_FILES; i++) {
        if (files[i].open && close_locked(i + STDIO_FD_COUNT) != 0) {
            all_closed = false;
        }
    }
    return all_closed;
}

/* ---- the offset ---- */

static uint32_t offset_of(const posix_file_t *slot) {
    return slot->past_end ? slot->offset_past_end : fat12_tell(&slot->file);
}

static fat12_result_t set_offset(posix_file_t *slot, uint32_t offset) {
    uint32_t size = fat12_size(&slot->file);
    slot->past_end = offset > size;
    slot->offset_past_end = offset;
    return fat12_seek(&slot->file, offset > size ? size : offset);
}

static uint32_t smaller(uint32_t a, uint32_t b) {
    return a < b ? a : b;
}

static fat12_result_t shorten(posix_file_t *slot, uint32_t length) {
    fat12_result_t result = fat12_seek(&slot->file, length);
    return result == FAT12_OK ? fat12_truncate(&slot->file) : result;
}

static fat12_result_t append_zeros(posix_file_t *slot, uint32_t new_size) {
    static const uint8_t zeros[64];
    fat12_result_t result = fat12_seek(&slot->file, fat12_size(&slot->file));
    uint32_t done;

    while (result == FAT12_OK && fat12_size(&slot->file) < new_size) {
        uint32_t chunk = smaller(new_size - fat12_size(&slot->file), sizeof(zeros));

        result = fat12_write(&slot->file, zeros, chunk, &done);
    }
    return result;
}

/* Grow the file to new_size with zeros; the position ends there. One that
 * did not fit goes back to the size it had, so a seek far past the end
 * cannot leave the volume full. */
static fat12_result_t grow(posix_file_t *slot, uint32_t new_size) {
    uint32_t size = fat12_size(&slot->file);
    fat12_result_t result = append_zeros(slot, new_size);

    if (result != FAT12_OK && fat12_size(&slot->file) > size) {
        shorten(slot, size);
    }
    return result;
}

/* Before a write at an offset past the end: zeros up to it */
static fat12_result_t fill_gap(posix_file_t *slot) {
    fat12_result_t result = grow(slot, slot->offset_past_end);

    return result == FAT12_OK ? set_offset(slot, slot->offset_past_end) : result;
}

/* ---- read, write ---- */

static int read_locked(int fd, char *buffer, int length) {
    posix_file_t *slot = file_of(fd);
    uint32_t got = 0;
    fat12_result_t result;
    if (slot == NULL) {
        return -1;
    }
    if (!slot->readable) {
        return posix_fail_errno(EBADF);
    }
    if (slot->past_end) {
        return 0;
    }
    result = fat12_read(&slot->file, buffer, (uint32_t) length, &got);
    return (result != FAT12_OK && got == 0) ? posix_fail(result) : (int) got;
}

int _read(int fd, char *buffer, int length) {
    int result;
    if (fd == STDIN_FD) {
        return posix_stdio_read(buffer, length);
    }
    if (is_stdio_fd(fd)) {
        return posix_fail_errno(EBADF);
    }
    if (length < 0) {
        return posix_fail_errno(EINVAL);
    }
    posix_lock();
    result = read_locked(fd, buffer, length);
    posix_unlock();
    return result;
}

static fat12_result_t write_bytes(posix_file_t *slot, const char *buffer, uint32_t length, uint32_t *done) {
    fat12_result_t result = FAT12_OK;
    if (slot->past_end && !slot->appending) {
        result = fill_gap(slot);
    }
    if (result == FAT12_OK) {
        result = fat12_write(&slot->file, buffer, length, done);
        slot->past_end = false;
    }
    if (result == FAT12_OK && slot->synchronous) {
        result = fat12_file_sync(&slot->file);
    }
    return result;
}

/* A short count is given for a write that ran out of room part way */
static int write_locked(int fd, const char *buffer, int length) {
    posix_file_t *slot = file_of(fd);
    uint32_t done = 0;
    fat12_result_t result;
    if (slot == NULL) {
        return -1;
    }
    if (!slot->writable) {
        return posix_fail_errno(EBADF);
    }
    if (length == 0) {
        return 0;                                   /* POSIX: no effect, the gap included */
    }
    result = write_bytes(slot, buffer, (uint32_t) length, &done);
    if (result != FAT12_OK && (done == 0 || slot->synchronous)) {
        return posix_fail(result);                  /* O_SYNC: written is not enough */
    }
    return (int) done;
}

int _write(int fd, char *buffer, int length) {
    int result;
    if (fd == STDIN_FD) {
        return posix_fail_errno(EBADF);
    }
    if (is_stdio_fd(fd)) {
        return posix_stdio_write(buffer, length);
    }
    if (length < 0) {
        return posix_fail_errno(EINVAL);
    }
    posix_lock();
    result = write_locked(fd, buffer, length);
    posix_unlock();
    return result;
}

/* ---- lseek ---- */

fat12_result_t posix_sync_written_files(void) {
    fat12_result_t result = FAT12_OK;
    for (int i = 0; i < FAT12_POSIX_MAX_FILES && result == FAT12_OK; i++) {
        if (files[i].open && files[i].writable) {
            result = fat12_file_sync(&files[i].file);
        }
    }
    return result;
}

static int64_t seek_base(const posix_file_t *slot, int whence) {
    switch (whence) {
    case SEEK_SET: return 0;
    case SEEK_CUR: return offset_of(slot);
    default:       return fat12_size(&slot->file);
    }
}

/* off_t may be narrower than a 4 GB file's offsets */
static bool fits_off_t(int64_t offset) {
    return offset <= UINT32_MAX && (off_t) offset >= 0 && (int64_t) (off_t) offset == offset;
}

static off_t lseek_locked(int fd, off_t offset, int whence) {
    posix_file_t *slot = file_of(fd);
    int64_t base;
    int64_t target;
    fat12_result_t result;
    if (slot == NULL) {
        return -1;
    }
    base = seek_base(slot, whence);
    if ((int64_t) offset > INT64_MAX - base) {
        return posix_fail_errno(EOVERFLOW);         /* a 64-bit off_t: the sum would overflow */
    }
    target = base + offset;
    if (target < 0) {
        return posix_fail_errno(EINVAL);
    }
    if (!fits_off_t(target)) {
        return posix_fail_errno(EOVERFLOW);
    }
    result = set_offset(slot, (uint32_t) target);
    return result == FAT12_OK ? (off_t) target : posix_fail(result);
}

off_t _lseek(int fd, off_t offset, int whence) {
    off_t result;
    if (is_stdio_fd(fd)) {
        return posix_fail_errno(ESPIPE);
    }
    if (whence != SEEK_SET && whence != SEEK_CUR && whence != SEEK_END) {
        return posix_fail_errno(EINVAL);
    }
    posix_lock();
    result = lseek_locked(fd, offset, whence);
    posix_unlock();
    return result;
}

/* ---- fstat, isatty ---- */

/* The directory entry is not read: no time, and the size as it is now */
static int fstat_locked(int fd, struct stat *st) {
    posix_file_t *slot = file_of(fd);
    fat12_info_t info = { .directory = false };
    if (slot == NULL) {
        return -1;
    }
    info.size = fat12_size(&slot->file);
    return posix_fill_stat(st, &info) ? 0 : -1;
}

static int fstat_console(struct stat *st) {
    memset(st, 0, sizeof(*st));
    st->st_mode = S_IFCHR | S_IRUSR | S_IWUSR;     /* a character device, so newlib line-buffers stdout */
    return 0;
}

int _fstat(int fd, struct stat *st) {
    int result;
    if (is_stdio_fd(fd)) {
        return fstat_console(st);
    }
    posix_lock();
    result = fstat_locked(fd, st);
    posix_unlock();
    return result;
}

static int isatty_locked(int fd) {
    if (file_of(fd) != NULL) {
        errno = ENOTTY;
    }
    return 0;                                       /* EBADF from file_of() otherwise */
}

int _isatty(int fd) {
    int result;
    if (is_stdio_fd(fd)) {
        return 1;
    }
    posix_lock();
    result = isatty_locked(fd);
    posix_unlock();
    return result;
}

/* ---- fsync ---- */

static int fsync_locked(int fd) {
    posix_file_t *slot = file_of(fd);
    fat12_result_t result;
    if (slot == NULL) {
        return -1;
    }
    result = fat12_file_sync(&slot->file);
    return result == FAT12_OK ? 0 : posix_fail(result);
}

int fsync(int fd) {
    int result;
    if (is_stdio_fd(fd)) {
        return posix_fail_errno(EINVAL);
    }
    posix_lock();
    result = fsync_locked(fd);
    posix_unlock();
    return result;
}

/* ---- ftruncate, truncate ---- */

/* The offset stays where it was, past the new end if need be */
static fat12_result_t set_length(posix_file_t *slot, uint32_t length) {
    uint32_t offset = offset_of(slot);
    uint32_t size = fat12_size(&slot->file);
    fat12_result_t result = FAT12_OK;
    if (length < size) {
        result = shorten(slot, length);
    } else if (length > size) {
        result = grow(slot, length);
    }
    if (result != FAT12_OK) {
        set_offset(slot, offset);
        return result;
    }
    return set_offset(slot, offset);
}

static int truncate_file(posix_file_t *slot, off_t length) {
    fat12_result_t result;
    if ((uint64_t) length > UINT32_MAX) {
        return posix_fail_errno(EFBIG);
    }
    result = set_length(slot, (uint32_t) length);
    if (result == FAT12_OK) {
        result = fat12_file_sync(&slot->file);
    }
    return result == FAT12_OK ? 0 : posix_fail(result);
}

static int ftruncate_locked(int fd, off_t length) {
    posix_file_t *slot = file_of(fd);
    if (slot == NULL) {
        return -1;
    }
    if (!slot->writable) {
        return posix_fail_errno(EBADF);
    }
    return truncate_file(slot, length);
}

int ftruncate(int fd, off_t length) {
    int result;
    if (is_stdio_fd(fd) || length < 0) {
        return posix_fail_errno(EINVAL);
    }
    posix_lock();
    result = ftruncate_locked(fd, length);
    posix_unlock();
    return result;
}

/* A file of its own, not a descriptor: truncate() must work with every
 * descriptor in use */
static int truncate_locked(const char *path, off_t length) {
    static posix_file_t scratch;
    fat12_volume_t *volume = posix_volume();
    const char *whole = volume != NULL ? posix_path(path, POSIX_PATH_FIRST) : NULL;
    fat12_result_t result;
    int outcome;
    int saved_errno;
    if (whole == NULL) {
        return -1;
    }
    result = fat12_open(volume, &scratch.file, whole, FAT12_WRITE);
    if (result != FAT12_OK) {
        return posix_fail(result);
    }
    if (open_elsewhere(&scratch.file, false)) {
        return posix_fail_errno(EBUSY);             /* nothing written through scratch: nothing to close */
    }
    scratch.past_end = false;
    outcome = truncate_file(&scratch, length);
    saved_errno = errno;
    result = fat12_close(&scratch.file);
    errno = saved_errno;
    return (outcome == 0 && result != FAT12_OK) ? posix_fail(result) : outcome;
}

int truncate(const char *path, off_t length) {
    int result;
    if (length < 0) {
        return posix_fail_errno(EINVAL);
    }
    posix_lock();
    result = truncate_locked(path, length);
    posix_unlock();
    return result;
}
