/*
 * Copyright (c) 2026 Serialcomms (GitHub).
 *
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Host tests of the C library interface (pico_fat12_posix): open() flags
 * against the Open Group specification, errno values, files open twice,
 * offsets past the end, stat, rename, unlink, directories, the current
 * directory, truncation and a full volume.
 *
 * The library's POSIX functions are renamed for the host build (see
 * run.sh), e.g. open -> pico_open, so they do not replace the host's.
 *
 * Usage: posix_test IMAGE [IMAGE ...]
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "dirent.h"
#include "fat12_posix.h"
#include "posix_stdio.h"
#include "ram_device.h"

/* The library's system calls, as renamed for the host build */
int pico_open(const char *path, int oflag, ...);
int pico_close(int fd);
int pico_read(int fd, char *buffer, int length);
int pico_write(int fd, char *buffer, int length);
off_t pico_lseek(int fd, off_t offset, int whence);
int pico_fstat(int fd, struct stat *st);
int pico_stat(const char *path, struct stat *st);
int pico_isatty(int fd);
int pico_unlink(const char *path);
int pico_link(const char *existing, const char *new_path);

#define FIRST_FD 3
#define MAX_FILES FAT12_POSIX_MAX_FILES

static int failures;
static int checks;

#define CHECK(condition) check((condition), #condition, __LINE__)

/* The call is made before errno is read (one statement, then the next) */
#define CHECK_ERRNO(call, error) do { \
        long result_ = (long) (call); \
        int errno_ = errno; \
        check_errno(result_ == -1, errno_, (error), #call, __LINE__); \
    } while (0)

static void check(int good, const char *what, int line) {
    checks++;
    if (!good) {
        failures++;
        printf("  FAIL line %d: %s\n", line, what);
    }
}

static void check_errno(int failed, int got, int wanted, const char *what, int line) {
    checks++;
    if (!failed || got != wanted) {
        failures++;
        printf("  FAIL line %d: %s: %s, errno %d (%s), wanted %d (%s)\n", line, what,
               failed ? "failed" : "did not fail", got, strerror(got), wanted, strerror(wanted));
    }
}

/* ---- what the Pico side would provide ---- */

static int lock_depth;
static int lock_faults;
static char console[64];
static int console_length;

void posix_lock(void) {
    lock_faults += (lock_depth != 0);
    lock_depth++;
}

void posix_unlock(void) {
    lock_faults += (lock_depth != 1);
    lock_depth--;
}

int posix_stdio_read(char *buffer, int length) {
    (void) buffer;
    (void) length;
    return 0;
}

int posix_stdio_write(const char *buffer, int length) {
    memcpy(console, buffer, (size_t) length);
    console_length = length;
    return length;
}

/* 2026-12-31 10:20:30, for every file the tests make */
static fat12_time_t test_clock(void) {
    return fat12_timestamp(2026, 12, 31, 10, 20, 30);
}

#define TEST_CLOCK_UNIX_TIME 1798712430        /* the same, as seconds from 1970, UTC */

/* ---- helpers ---- */

static int make_file(const char *path, const char *text) {
    int fd = pico_open(path, O_WRONLY | O_CREAT | O_TRUNC);
    int written = pico_write(fd, (char *) text, (int) strlen(text));
    return pico_close(fd) == 0 && written == (int) strlen(text);
}

static int file_holds(const char *path, const char *text) {
    char buffer[128] = { 0 };
    int fd = pico_open(path, O_RDONLY);
    int got = pico_read(fd, buffer, sizeof(buffer) - 1);
    pico_close(fd);
    return got == (int) strlen(text) && memcmp(buffer, text, strlen(text)) == 0;
}

static long size_of(const char *path) {
    struct stat st;
    return pico_stat(path, &st) == 0 ? (long) st.st_size : -1;
}

/* ---- tests ---- */

static void test_no_volume(void) {
    struct stat st;

    CHECK_ERRNO(pico_open("/a.txt", O_RDONLY), ENODEV);
    CHECK_ERRNO(pico_stat("/", &st), ENODEV);
    CHECK_ERRNO(mkdir("/d", 0777), ENODEV);
    CHECK(opendir("/") == NULL && errno == ENODEV);
}

static void test_attach(fat12_volume_t *volume) {
    fat12_volume_t other = { .mounted = false };

    CHECK(!fat12_posix_attach(NULL));
    CHECK(!fat12_posix_attach(&other));            /* not mounted */
    CHECK(fat12_posix_attach(volume));
    CHECK(!fat12_posix_attach(volume));            /* one at a time */
}

static void test_open_flags(void) {
    int fd;

    CHECK_ERRNO(pico_open("/none.txt", O_RDONLY), ENOENT);
    CHECK_ERRNO(pico_open("/none.txt", O_WRONLY), ENOENT);
    CHECK_ERRNO(pico_open("/none.txt", O_WRONLY | O_RDWR), EINVAL);

    fd = pico_open("/flags.txt", O_WRONLY | O_CREAT);
    CHECK(fd == FIRST_FD);
    CHECK(pico_write(fd, "hello", 5) == 5);
    CHECK(pico_close(fd) == 0);

    CHECK_ERRNO(pico_open("/flags.txt", O_WRONLY | O_CREAT | O_EXCL), EEXIST);
    fd = pico_open("/flags.txt", O_WRONLY | O_EXCL);       /* O_EXCL alone: no effect */
    CHECK(fd >= 0 && pico_close(fd) == 0);

    fd = pico_open("/flags.txt", O_RDONLY | O_TRUNC);      /* no write access: not truncated */
    CHECK(fd >= 0 && pico_close(fd) == 0);
    CHECK(size_of("/flags.txt") == 5);

    fd = pico_open("/flags.txt", O_WRONLY | O_APPEND);
    CHECK(pico_lseek(fd, 0, SEEK_SET) == 0);
    CHECK(pico_write(fd, " there", 6) == 6);               /* at the end, wherever the offset was */
    CHECK(pico_close(fd) == 0);
    CHECK(file_holds("/flags.txt", "hello there"));

    fd = pico_open("/flags.txt", O_RDWR | O_TRUNC);
    CHECK(fd >= 0 && pico_close(fd) == 0);
    CHECK(size_of("/flags.txt") == 0);

    fd = pico_open("/reader.txt", O_RDONLY | O_CREAT);     /* created, then opened to read */
    CHECK(fd >= 0 && pico_close(fd) == 0);
    CHECK(size_of("/reader.txt") == 0);
    CHECK_ERRNO(pico_open("/reader.txt", O_RDONLY | O_CREAT | O_EXCL), EEXIST);

    fd = pico_open("/sync.txt", O_WRONLY | O_CREAT | O_SYNC);
    CHECK(pico_write(fd, "kept", 4) == 4);
    CHECK(size_of("/sync.txt") == 4);                      /* on the disk before the close */
    CHECK(pico_close(fd) == 0);
}

static void test_open_directories(void) {
    CHECK(mkdir("/opendir", 0777) == 0);
    CHECK(make_file("/opendir/file.txt", "x"));

    CHECK_ERRNO(pico_open("/", O_RDONLY), EISDIR);
    CHECK_ERRNO(pico_open("/opendir", O_RDONLY), EISDIR);
    CHECK_ERRNO(pico_open("/opendir", O_RDONLY | O_DIRECTORY), EISDIR);
    CHECK_ERRNO(pico_open("/opendir/file.txt", O_RDONLY | O_DIRECTORY), ENOTDIR);
    CHECK_ERRNO(pico_open("/missing", O_RDONLY | O_DIRECTORY), ENOENT);
    CHECK_ERRNO(pico_open("/opendir/file.txt/below", O_RDONLY), ENOTDIR);
}

static void test_descriptors_run_out(void) {
    int fds[MAX_FILES];
    char name[32];

    for (int i = 0; i < MAX_FILES; i++) {
        snprintf(name, sizeof(name), "/many%d.txt", i);
        fds[i] = pico_open(name, O_WRONLY | O_CREAT);
        CHECK(fds[i] == FIRST_FD + i);
    }
    CHECK_ERRNO(pico_open("/one_more.txt", O_WRONLY | O_CREAT), EMFILE);

    CHECK(pico_close(fds[1]) == 0);
    CHECK(pico_open("/one_more.txt", O_WRONLY | O_CREAT) == fds[1]);       /* the lowest free */
    for (int i = 0; i < MAX_FILES; i++) {
        CHECK(pico_close(fds[i]) == 0);
    }
    CHECK_ERRNO(pico_close(fds[0]), EBADF);
}

static void test_bad_descriptors(void) {
    char byte;
    struct stat st;
    int fd;

    CHECK_ERRNO(pico_read(FIRST_FD, &byte, 1), EBADF);
    CHECK_ERRNO(pico_write(FIRST_FD + MAX_FILES, &byte, 1), EBADF);
    CHECK_ERRNO(pico_lseek(-1, 0, SEEK_SET), EBADF);
    CHECK_ERRNO(pico_fstat(99, &st), EBADF);
    CHECK_ERRNO(fsync(FIRST_FD), EBADF);
    CHECK_ERRNO(ftruncate(FIRST_FD, 0), EBADF);

    CHECK(make_file("/access.txt", "abc"));
    fd = pico_open("/access.txt", O_RDONLY);
    CHECK_ERRNO(pico_write(fd, "x", 1), EBADF);
    CHECK_ERRNO(ftruncate(fd, 0), EBADF);
    CHECK_ERRNO(pico_read(fd, &byte, -1), EINVAL);
    CHECK(pico_close(fd) == 0);

    fd = pico_open("/access.txt", O_WRONLY);
    CHECK_ERRNO(pico_read(fd, &byte, 1), EBADF);
    CHECK(pico_close(fd) == 0);
}

static void test_offsets(void) {
    char buffer[16] = { 0 };
    int fd = pico_open("/seek.txt", O_RDWR | O_CREAT | O_TRUNC);

    CHECK(pico_write(fd, "0123456789", 10) == 10);
    CHECK(pico_lseek(fd, 0, SEEK_CUR) == 10);
    CHECK(pico_lseek(fd, -4, SEEK_END) == 6);
    CHECK(pico_read(fd, buffer, 2) == 2 && memcmp(buffer, "67", 2) == 0);
    CHECK(pico_lseek(fd, -3, SEEK_CUR) == 5);
    CHECK(pico_lseek(fd, 2, SEEK_SET) == 2);
    CHECK_ERRNO(pico_lseek(fd, -3, SEEK_SET), EINVAL);
    CHECK_ERRNO(pico_lseek(fd, 0, 99), EINVAL);
    CHECK(pico_lseek(fd, 0, SEEK_CUR) == 2);               /* a refused seek moves nothing */
    CHECK(pico_close(fd) == 0);
}

/* lseek() past the end is allowed; a write there fills the gap with zeros */
static void test_offset_past_the_end(void) {
    char buffer[16];
    int fd = pico_open("/gap.txt", O_RDWR | O_CREAT | O_TRUNC);

    CHECK(pico_write(fd, "ab", 2) == 2);
    CHECK(pico_lseek(fd, 6, SEEK_SET) == 6);
    CHECK(pico_lseek(fd, 0, SEEK_CUR) == 6);
    CHECK(pico_read(fd, buffer, sizeof(buffer)) == 0);     /* nothing there yet */
    CHECK(size_of("/gap.txt") <= 2);                        /* and the seek alone grows nothing */
    CHECK(pico_lseek(fd, 2, SEEK_CUR) == 8);

    CHECK(pico_write(fd, "yz", 2) == 2);
    CHECK(pico_lseek(fd, 0, SEEK_CUR) == 10);
    CHECK(pico_lseek(fd, 0, SEEK_SET) == 0);
    CHECK(pico_read(fd, buffer, sizeof(buffer)) == 10);
    CHECK(memcmp(buffer, "ab\0\0\0\0\0\0yz", 10) == 0);
    CHECK(pico_close(fd) == 0);
}

static void test_stat(void) {
    struct stat st;
    int fd;

    CHECK(make_file("/stat.txt", "seven b"));
    CHECK(pico_stat("/stat.txt", &st) == 0);
    CHECK(S_ISREG(st.st_mode) && (st.st_mode & S_IWUSR));
    CHECK(st.st_size == 7 && st.st_nlink == 1 && st.st_blocks == 1);
    CHECK(st.st_mtime == TEST_CLOCK_UNIX_TIME);

    CHECK(mkdir("/statdir", 0777) == 0);
    CHECK(pico_stat("/statdir", &st) == 0 && S_ISDIR(st.st_mode));
    CHECK(pico_stat("/", &st) == 0 && S_ISDIR(st.st_mode));
    CHECK_ERRNO(pico_stat("/absent", &st), ENOENT);
    CHECK_ERRNO(pico_stat("", &st), ENOENT);
    CHECK_ERRNO(pico_stat(NULL, &st), EFAULT);

    fd = pico_open("/stat.txt", O_RDONLY);
    CHECK(pico_fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 7);
    CHECK(pico_close(fd) == 0);
}

static void test_console_descriptors(void) {
    struct stat st;
    char byte;

    CHECK(pico_isatty(1) == 1);
    CHECK(pico_fstat(1, &st) == 0 && S_ISCHR(st.st_mode));
    CHECK(pico_write(1, "out", 3) == 3 && console_length == 3 && memcmp(console, "out", 3) == 0);
    CHECK(pico_close(2) == 0);
    CHECK_ERRNO(pico_write(0, "x", 1), EBADF);
    CHECK_ERRNO(pico_read(1, &byte, 1), EBADF);
    CHECK_ERRNO(pico_lseek(0, 0, SEEK_SET), ESPIPE);
    CHECK_ERRNO(fsync(1), EINVAL);

    CHECK(make_file("/tty.txt", ""));
    int fd = pico_open("/tty.txt", O_RDONLY);
    errno = 0;
    CHECK(pico_isatty(fd) == 0 && errno == ENOTTY);
    CHECK(pico_close(fd) == 0);
}

static void test_unlink(void) {
    int fd;

    CHECK(make_file("/gone.txt", "x"));
    CHECK(pico_unlink("/gone.txt") == 0);
    CHECK_ERRNO(pico_unlink("/gone.txt"), ENOENT);
    CHECK_ERRNO(pico_unlink("/"), EPERM);

    CHECK(mkdir("/unlinked", 0777) == 0);
    CHECK_ERRNO(pico_unlink("/unlinked"), EPERM);
    CHECK(rmdir("/unlinked") == 0);

    CHECK(make_file("/held.txt", "x"));
    fd = pico_open("/held.txt", O_RDONLY);
    CHECK_ERRNO(pico_unlink("/held.txt"), EBUSY);          /* differs from POSIX: see the README */
    CHECK(pico_close(fd) == 0);
    CHECK(pico_unlink("/held.txt") == 0);

    CHECK_ERRNO(pico_link("/a", "/b"), EMLINK);
}

static void test_rename(void) {
    CHECK(make_file("/old.txt", "old"));
    CHECK(rename("/old.txt", "/new.txt") == 0);
    CHECK(size_of("/old.txt") == -1 && file_holds("/new.txt", "old"));
    CHECK_ERRNO(rename("/old.txt", "/other.txt"), ENOENT);

    CHECK(make_file("/victim.txt", "to be replaced"));
    CHECK(rename("/new.txt", "/victim.txt") == 0);         /* POSIX: the target is replaced */
    CHECK(size_of("/new.txt") == -1 && file_holds("/victim.txt", "old"));

    CHECK(rename("/victim.txt", "/victim.txt") == 0);      /* onto itself */
    CHECK(file_holds("/victim.txt", "old"));
    CHECK_ERRNO(rename("/absent.txt", "/absent.txt"), ENOENT);

    CHECK(mkdir("/into", 0777) == 0);
    CHECK(rename("/victim.txt", "/into/moved.txt") == 0);  /* to another directory */
    CHECK(file_holds("/into/moved.txt", "old"));

    CHECK_ERRNO(rename("/", "/x"), EBUSY);
    CHECK_ERRNO(rename("/into", "/"), EBUSY);
    CHECK_ERRNO(rename(NULL, "/x"), EFAULT);
}

static void test_rename_onto_directories(void) {
    struct stat st;

    CHECK(mkdir("/full", 0777) == 0 && make_file("/full/in.txt", "x"));
    CHECK(mkdir("/empty", 0777) == 0 && mkdir("/mover", 0777) == 0);
    CHECK(make_file("/plain.txt", "p"));

    CHECK_ERRNO(rename("/plain.txt", "/empty"), EISDIR);
    CHECK_ERRNO(rename("/mover", "/plain.txt"), ENOTDIR);
    CHECK_ERRNO(rename("/mover", "/full"), ENOTEMPTY);
    CHECK(mkdir("/full/target", 0777) == 0);
    CHECK_ERRNO(rename("/mover", "/full/target"), EINVAL);     /* a directory is not moved, and the target stays */
    CHECK(pico_stat("/full/target", &st) == 0 && S_ISDIR(st.st_mode));
    CHECK_ERRNO(rename("/mover", "/full/moved"), EINVAL);
    CHECK(rmdir("/full/target") == 0);
    CHECK(rename("/full", "/empty") == 0);                 /* a directory replaces an empty one */
    CHECK(file_holds("/empty/in.txt", "x") && size_of("/full") == -1);
}

/* The library keeps a file's size in each handle: a writer has a file alone */
static void test_files_open_twice(void) {
    int reader;
    int writer;

    CHECK(make_file("/twice.txt", "shared"));
    reader = pico_open("/twice.txt", O_RDONLY);
    CHECK(reader >= 0);
    writer = pico_open("/TWICE.TXT", O_RDONLY);                /* readers share */
    CHECK(writer >= 0 && pico_close(writer) == 0);
    CHECK_ERRNO(pico_open("/twice.txt", O_WRONLY), EBUSY);
    CHECK_ERRNO(pico_open("/twice.txt", O_RDWR | O_TRUNC), EBUSY);
    CHECK_ERRNO(truncate("/twice.txt", 0), EBUSY);
    CHECK_ERRNO(rename("/twice.txt", "/moved.txt"), EBUSY);
    CHECK(make_file("/onto.txt", "x"));
    CHECK_ERRNO(rename("/onto.txt", "/twice.txt"), EBUSY);
    CHECK(pico_close(reader) == 0);
    CHECK(file_holds("/twice.txt", "shared"));                 /* O_TRUNC emptied nothing */

    writer = pico_open("/twice.txt", O_WRONLY);
    CHECK(writer >= 0);
    CHECK_ERRNO(pico_open("/twice.txt", O_RDONLY), EBUSY);
    CHECK_ERRNO(pico_open("/twice.txt", O_WRONLY | O_CREAT | O_EXCL), EEXIST);
    CHECK(pico_close(writer) == 0);
    CHECK(pico_unlink("/twice.txt") == 0 && pico_unlink("/onto.txt") == 0);
}

static void test_names(void) {
    struct stat st;

    CHECK_ERRNO(pico_open("/toolongname.txt", O_WRONLY | O_CREAT), EINVAL);
    CHECK_ERRNO(mkdir("/a+b", 0777), EINVAL);
    CHECK(make_file("/Mixed.Txt", "case"));
    CHECK(file_holds("\\MIXED.TXT", "case"));                   /* either separator */
    CHECK(pico_stat("/mixed.txt", &st) == 0 && st.st_size == 4);
    CHECK(rename("/mixed.txt", "/MIXED.TXT") == 0);            /* one name, two spellings */
    CHECK(file_holds("/mixed.txt", "case"));
    CHECK(pico_unlink("/mixed.txt") == 0);
}

/* Found by the sweep of 31 December 2026 */
static void test_failed_extension_gives_the_space_back(void) {
    struct stat st;
    int fd = pico_open("/huge.bin", O_RDWR | O_CREAT | O_TRUNC);

    CHECK(pico_write(fd, "abc", 3) == 3);
    CHECK(pico_lseek(fd, 1, SEEK_SET) == 1);
    CHECK_ERRNO(ftruncate(fd, 0x7fffffff), ENOSPC);
    CHECK(pico_lseek(fd, 0, SEEK_CUR) == 1);               /* the offset is where it was */
    CHECK(pico_fstat(fd, &st) == 0 && st.st_size == 3);
    CHECK(pico_lseek(fd, 0x7ffffff0, SEEK_SET) == 0x7ffffff0);
    CHECK_ERRNO(pico_write(fd, "x", 1), ENOSPC);
    CHECK(pico_fstat(fd, &st) == 0 && st.st_size == 3);
    CHECK(pico_lseek(fd, 10, SEEK_SET) == 10);
    CHECK(pico_write(fd, "", 0) == 0);                     /* a write of nothing fills no gap */
    CHECK(pico_fstat(fd, &st) == 0 && st.st_size == 3);
    CHECK(pico_close(fd) == 0);
    CHECK(mkdir("/roomleft", 0777) == 0 && rmdir("/roomleft") == 0);
    CHECK(pico_unlink("/huge.bin") == 0);
}

static void test_paths_that_must_be_directories(void) {
    struct stat st;

    CHECK(make_file("/plainf.txt", "x") && mkdir("/realdir", 0777) == 0);
    CHECK_ERRNO(pico_stat("/plainf.txt/", &st), ENOTDIR);
    CHECK_ERRNO(pico_stat("/plainf.txt/.", &st), ENOTDIR);
    CHECK_ERRNO(pico_stat("/plainf.txt/..", &st), ENOTDIR);
    CHECK_ERRNO(pico_stat("/nowhere/../plainf.txt", &st), ENOENT);
    CHECK_ERRNO(pico_unlink("/plainf.txt/"), ENOTDIR);
    CHECK_ERRNO(pico_open("/newfile/", O_WRONLY | O_CREAT), ENOENT);
    CHECK_ERRNO(pico_stat("/newfile", &st), ENOENT);
    CHECK(pico_stat("/realdir/", &st) == 0 && pico_stat("/realdir/.", &st) == 0 && S_ISDIR(st.st_mode));
    CHECK(pico_stat("/realdir/../plainf.txt", &st) == 0);
    CHECK(mkdir("/slashed/", 0777) == 0 && rmdir("/slashed/") == 0);
    CHECK_ERRNO(rmdir("/realdir/."), EINVAL);
    CHECK(rmdir("/realdir") == 0 && pico_unlink("/plainf.txt") == 0);
}

static void test_create_for_reading_what_is_there(void) {
    int first;
    int second;

    CHECK(make_file("/shared.txt", "both"));
    first = pico_open("/shared.txt", O_RDONLY);
    second = pico_open("/shared.txt", O_RDONLY | O_CREAT);    /* not opened for writing on the way */
    CHECK(first >= 0 && second >= 0);
    CHECK_ERRNO(pico_open("/shared.txt", O_RDONLY | O_CREAT | O_EXCL), EEXIST);
    CHECK(pico_close(first) == 0 && pico_close(second) == 0 && pico_unlink("/shared.txt") == 0);
}

static void test_stat_while_writing(void) {
    struct stat st;
    char buffer[8];
    int fd = pico_open("/growing.txt", O_RDWR | O_CREAT | O_APPEND);

    CHECK(pico_write(fd, "12345", 5) == 5);
    CHECK(pico_stat("/growing.txt", &st) == 0 && st.st_size == 5);
    CHECK(pico_close(fd) == 0);

    fd = pico_open("/growing.txt", O_RDWR | O_APPEND);     /* the offset starts at 0 all the same */
    CHECK(pico_lseek(fd, 0, SEEK_CUR) == 0);
    CHECK(pico_read(fd, buffer, 5) == 5 && memcmp(buffer, "12345", 5) == 0);
    CHECK(pico_close(fd) == 0 && pico_unlink("/growing.txt") == 0);
}

static void test_truncate_with_every_descriptor_in_use(void) {
    int fds[MAX_FILES];
    char name[32];

    CHECK(make_file("/tocut.txt", "0123456789"));
    for (int i = 0; i < MAX_FILES; i++) {
        snprintf(name, sizeof(name), "/busy%d.txt", i);
        fds[i] = pico_open(name, O_WRONLY | O_CREAT);
    }
    CHECK(truncate("/tocut.txt", 4) == 0 && size_of("/tocut.txt") == 4);
    CHECK_ERRNO(truncate("/absent.txt", 0), ENOENT);
    CHECK_ERRNO(truncate("/busy0.txt", 0), EBUSY);
    for (int i = 0; i < MAX_FILES; i++) {
        snprintf(name, sizeof(name), "/busy%d.txt", i);
        CHECK(pico_close(fds[i]) == 0 && pico_unlink(name) == 0);
    }
    CHECK(pico_unlink("/tocut.txt") == 0);
}

static void test_directories_in_use(void) {
    char buffer[32];
    DIR *dir;

    CHECK(mkdir("/inuse", 0777) == 0 && mkdir("/inuse/deep", 0777) == 0 && mkdir("/inuse/spare", 0777) == 0);
    dir = opendir("/inuse/deep");
    CHECK(dir != NULL);
    CHECK_ERRNO(rmdir("/inuse/deep"), EBUSY);              /* being listed */
    CHECK_ERRNO(rename("/inuse/spare", "/inuse/deep"), EBUSY);
    CHECK(closedir(dir) == 0);

    CHECK(chdir("/inuse/deep") == 0);
    CHECK_ERRNO(rmdir("/inuse/deep"), EBUSY);              /* the current directory */
    CHECK_ERRNO(rename("/inuse", "/elsewher"), EBUSY);    /* and one above it */
    CHECK(getcwd(buffer, sizeof(buffer)) != NULL && pico_stat(".", &(struct stat) { 0 }) == 0);
    CHECK(chdir("/") == 0);
    CHECK(rmdir("/inuse/deep") == 0 && rmdir("/inuse/spare") == 0 && rmdir("/inuse") == 0);
}

/* 8.3 names keep no dot at the end: "A." is "A", and must not be taken for
 * another file that is in the way */
static void test_one_name_spelt_with_a_dot(void) {
    CHECK(make_file("/dotted", "kept"));
    CHECK(rename("/dotted", "/dotted.") == 0);
    CHECK(file_holds("/DOTTED", "kept") && file_holds("/dotted.", "kept"));
    CHECK(pico_unlink("/dotted.") == 0);
}

static void test_bad_descriptor_is_not_a_tty(void) {
    errno = 0;
    CHECK(pico_isatty(FIRST_FD + MAX_FILES - 1) == 0 && errno == EBADF);
}

static void test_directories(void) {
    CHECK(mkdir("/tree", 0777) == 0);
    CHECK_ERRNO(mkdir("/tree", 0777), EEXIST);
    CHECK_ERRNO(mkdir("/", 0777), EEXIST);
    CHECK_ERRNO(mkdir("/absent/below", 0777), ENOENT);
    CHECK(mkdir("/tree/branch", 0777) == 0);
    CHECK(make_file("/tree/branch/leaf.txt", "leaf"));

    CHECK_ERRNO(rmdir("/tree"), ENOTEMPTY);
    CHECK_ERRNO(rmdir("/tree/branch/leaf.txt"), ENOTDIR);
    CHECK_ERRNO(rmdir("/absent"), ENOENT);
    CHECK_ERRNO(rmdir("/"), EBUSY);
    CHECK(pico_unlink("/tree/branch/leaf.txt") == 0);
    CHECK(rmdir("/tree/branch") == 0 && rmdir("/tree") == 0);
}

static void test_current_directory(void) {
    char buffer[64];
    char tiny[4];

    CHECK(getcwd(buffer, sizeof(buffer)) == buffer && strcmp(buffer, "/") == 0);
    CHECK(mkdir("/home", 0777) == 0 && mkdir("/home/user", 0777) == 0);
    CHECK(chdir("/HOME/USER") == 0);                 /* as stored */
    CHECK(strcmp(getcwd(buffer, sizeof(buffer)), "/HOME/USER") == 0);                 /* as stored */

    CHECK(make_file("here.txt", "relative"));              /* no leading "/": from the current directory */
    CHECK(file_holds("/home/user/here.txt", "relative"));
    CHECK(file_holds("./here.txt", "relative"));
    CHECK(file_holds("../user/here.txt", "relative"));
    CHECK(file_holds("//home/./user/../user//here.txt", "relative"));

    CHECK(chdir("..") == 0 && strcmp(getcwd(buffer, sizeof(buffer)), "/HOME") == 0);
    CHECK(chdir("../../..") == 0 && strcmp(getcwd(buffer, sizeof(buffer)), "/") == 0);     /* ".." of the root */
    CHECK_ERRNO(chdir("/home/user/here.txt"), ENOTDIR);
    CHECK_ERRNO(chdir("/nowhere"), ENOENT);
    CHECK(strcmp(getcwd(buffer, sizeof(buffer)), "/") == 0);

    CHECK(chdir("/home") == 0);
    CHECK(getcwd(tiny, sizeof(tiny)) == NULL && errno == ERANGE);
    CHECK(getcwd(NULL, 16) == NULL && errno == EINVAL);
    CHECK(chdir("/") == 0);
}

static void test_long_paths(void) {
    char path[FAT12_POSIX_PATH_MAX + 8];
    struct stat st;

    memset(path, 'a', sizeof(path));
    path[0] = '/';
    path[sizeof(path) - 1] = '\0';
    CHECK_ERRNO(pico_stat(path, &st), ENAMETOOLONG);
    CHECK_ERRNO(pico_open(path, O_RDONLY), ENAMETOOLONG);
    CHECK_ERRNO(rename("/home", path), ENAMETOOLONG);
}

/* readdir() gives the same struct dirent each time, so one name is checked before the next is read */
static int next_is(DIR *dir, const char *name) {
    struct dirent *entry = readdir(dir);
    return entry != NULL && strcmp(entry->d_name, name) == 0;
}

static int names_listed(DIR *dir, const char *first, const char *second) {
    return next_is(dir, first) && next_is(dir, second);
}

static void test_listing(void) {
    struct dirent entry;
    struct dirent *result;
    DIR *dir;

    CHECK(mkdir("/list", 0777) == 0 && mkdir("/list/sub", 0777) == 0);
    CHECK(make_file("/list/file.txt", "f"));

    dir = opendir("/list");
    CHECK(dir != NULL);
    result = readdir(dir);
    CHECK(result != NULL && strcmp(result->d_name, "SUB") == 0 && result->d_type == DT_DIR);
    CHECK(telldir(dir) == 1);
    result = readdir(dir);
    CHECK(result != NULL && strcmp(result->d_name, "FILE.TXT") == 0 && result->d_type == DT_REG);
    errno = 0;
    CHECK(readdir(dir) == NULL && errno == 0);             /* the end is not an error */

    rewinddir(dir);
    CHECK(telldir(dir) == 0 && names_listed(dir, "SUB", "FILE.TXT"));
    seekdir(dir, 1);
    CHECK(readdir_r(dir, &entry, &result) == 0 && result == &entry && strcmp(entry.d_name, "FILE.TXT") == 0);
    CHECK(readdir_r(dir, &entry, &result) == 0 && result == NULL);
    CHECK(closedir(dir) == 0);

    CHECK(chdir("/list") == 0);
    dir = opendir(".");
    CHECK(dir != NULL && names_listed(dir, "SUB", "FILE.TXT") && closedir(dir) == 0);
    CHECK(chdir("/") == 0);

    errno = 0;
    CHECK(opendir("/list/file.txt") == NULL && errno == ENOTDIR);
    CHECK(opendir("/absent") == NULL && errno == ENOENT);
    CHECK_ERRNO(closedir(NULL), EBADF);
}

static void test_truncate(void) {
    char buffer[16] = { 0 };
    int fd;

    CHECK(make_file("/cut.txt", "0123456789"));
    fd = pico_open("/cut.txt", O_RDWR);
    CHECK(pico_lseek(fd, 8, SEEK_SET) == 8);
    CHECK(ftruncate(fd, 4) == 0);
    CHECK(pico_lseek(fd, 0, SEEK_CUR) == 8);               /* the offset stays, now past the end */
    CHECK(size_of("/cut.txt") == 4);
    CHECK(ftruncate(fd, 6) == 0);                          /* longer: zeros */
    CHECK(pico_lseek(fd, 0, SEEK_SET) == 0);
    CHECK(pico_read(fd, buffer, sizeof(buffer)) == 6 && memcmp(buffer, "0123\0\0", 6) == 0);
    CHECK_ERRNO(ftruncate(fd, -1), EINVAL);
    CHECK(pico_close(fd) == 0);

    CHECK(truncate("/cut.txt", 2) == 0 && file_holds("/cut.txt", "01"));
    CHECK(truncate("/cut.txt", 2) == 0 && size_of("/cut.txt") == 2);
    CHECK_ERRNO(truncate("/absent.txt", 0), ENOENT);
    CHECK_ERRNO(truncate("/list", 0), EISDIR);
}

/* A write that runs out of room gives a short count, and the next ENOSPC */
static void test_full_volume(void) {
    static char block[32768];
    int fd = pico_open("/fill.bin", O_WRONLY | O_CREAT | O_TRUNC);
    int written = (int) sizeof(block);
    long total = 0;

    memset(block, 0x5A, sizeof(block));
    while (written == (int) sizeof(block)) {
        written = pico_write(fd, block, sizeof(block));
        total += written > 0 ? written : 0;
    }
    CHECK(written >= 0 && written < (int) sizeof(block));
    CHECK_ERRNO(pico_write(fd, block, sizeof(block)), ENOSPC);
    CHECK(pico_close(fd) == 0);
    CHECK(size_of("/fill.bin") == total && total > 1024 * 1024);
    CHECK_ERRNO(mkdir("/no_room", 0777), ENOSPC);
    CHECK(pico_unlink("/fill.bin") == 0);
    CHECK(mkdir("/roomnow", 0777) == 0);
}

static void test_detach_closes_files(void) {
    char byte = 'x';
    int fd = pico_open("/leftopen.txt", O_WRONLY | O_CREAT);

    CHECK(pico_write(fd, "kept", 4) == 4);
    DIR *dir = opendir("/home");
    struct dirent entry;
    struct dirent *result;

    CHECK(chdir("/home") == 0);
    CHECK(fat12_posix_detach());
    errno = 0;
    CHECK(readdir(dir) == NULL && errno == EBADF);         /* an error, not the end */
    CHECK(readdir_r(dir, &entry, &result) == EBADF && result == NULL);
    CHECK(closedir(dir) == 0);
    CHECK_ERRNO(pico_write(fd, &byte, 1), EBADF);
    CHECK_ERRNO(pico_open("/leftopen.txt", O_RDONLY), ENODEV);
}

static void test_attach_again(fat12_volume_t *volume) {
    char buffer[8];

    CHECK(fat12_posix_attach(volume));
    CHECK(strcmp(getcwd(buffer, sizeof(buffer)), "/") == 0);       /* the current directory starts again */
    CHECK(file_holds("/leftopen.txt", "kept"));
    CHECK(fat12_posix_detach());
}

/* ---- one volume ---- */

static void run_tests(fat12_volume_t *volume) {
    test_no_volume();
    test_attach(volume);
    test_open_flags();
    test_open_directories();
    test_descriptors_run_out();
    test_bad_descriptors();
    test_offsets();
    test_offset_past_the_end();
    test_stat();
    test_console_descriptors();
    test_unlink();
    test_rename();
    test_rename_onto_directories();
    test_files_open_twice();
    test_names();
    test_failed_extension_gives_the_space_back();
    test_paths_that_must_be_directories();
    test_create_for_reading_what_is_there();
    test_stat_while_writing();
    test_truncate_with_every_descriptor_in_use();
    test_directories_in_use();
    test_one_name_spelt_with_a_dot();
    test_bad_descriptor_is_not_a_tty();
    test_directories();
    test_current_directory();
    test_long_paths();
    test_listing();
    test_truncate();
    test_full_volume();
    test_detach_closes_files();
    test_attach_again(volume);
}

static void test_image(const char *path) {
    static fat12_volume_t volume;
    ram_device_t ram;
    fat12_device_t device;

    printf("%s\n", path);
    if (!ram_device_load(&ram, path)) {
        printf("  cannot load %s\n", path);
        failures++;
        return;
    }
    device = ram_device(&ram);
    CHECK(fat12_mount(&volume, &device, test_clock) == FAT12_OK);
    run_tests(&volume);
    CHECK(fat12_unmount(&volume) == FAT12_OK);
    CHECK(ram_device_save(&ram, path));
    ram_device_free(&ram);
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);              /* failures are seen even if a later test stops the run */
    for (int i = 1; i < argc; i++) {
        test_image(argv[i]);
    }
    CHECK(lock_depth == 0 && lock_faults == 0);
    printf("%d checks, %d failed\n", checks, failures);
    return failures != 0;
}
