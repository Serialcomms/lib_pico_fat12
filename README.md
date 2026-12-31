# lib_pico_fat12

A small FAT12 file system for the Raspberry Pi Pico C SDK: files and
directories with 8.3 names on any 512-byte block device, and an adapter for
the flash disk of [lib_pico_usb](https://github.com/Serialcomms/lib_pico_usb_Preview),
so that a Pico can write files on the disk it shows a USB host.

* 8.3 names; lower case accepted, stored upper case. Files a host gave long
  names are reached by their short alias (`README~1.TXT`); their long-name
  entries are skipped in listings and removed with the file.
* Subdirectories: `mkdir`, `rmdir`, listing, paths with `/`.
* Open, read, write, seek, append, truncate (on open, or at the position
  with `fat12_truncate()`), remove, rename (a file may move between
  directories), stat, free space, volume label and serial number.
* Optional C library interface: `fopen()`, `open()`, `stat()`, `opendir()`
  and the rest on a volume.
* No allocation. One 512-byte block buffer per volume, shared by every open
  file and directory: a volume is about 580 bytes, a file 32.
* About 5 KB of code (5.3 KB on Cortex-M0+, 5.2 KB on Cortex-M33).
* Not thread-safe: use a volume from one thread at a time.

## Use

```cmake
add_subdirectory(path/to/lib_pico_usb_Preview/lib_pico_usb lib_pico_usb)   # first
add_subdirectory(path/to/lib_pico_fat12 lib_pico_fat12)
target_link_libraries(my_app pico_fat12_usb_msc)     # or pico_fat12 on a device of your own
```

```c
#include "fat12_usb_msc.h"

fat12_usb_msc_t fs;
fat12_file_t file;
uint32_t written;

if (fat12_usb_msc_mount(&fs, &msc, &disk, NULL) == FAT12_OK) {
    fat12_mkdir(&fs.volume, "LOGS");
    fat12_open(&fs.volume, &file, "LOGS/BOOT.LOG", FAT12_WRITE | FAT12_CREATE | FAT12_APPEND);
    fat12_write(&file, "boot\r\n", 6, &written);
    fat12_close(&file);
    fat12_usb_msc_unmount(&fs);
}
```

`msc` and `disk` are lib_pico_usb's `usb_msc_t` and `usb_msc_flash_t`
(its USING.md, section 14). Calls that can fail return a `fat12_result_t`;
`fat12_result_string()` turns one into text.

## C library interface

```cmake
target_link_libraries(my_app pico_fat12_usb_msc pico_fat12_posix)
```

```c
#include "fat12_posix.h"

fat12_usb_msc_mount(&fs, &msc, &disk, NULL);    /* or fat12_mount() */
fat12_posix_attach(&fs.volume);

FILE *log = fopen("/logs/boot.log", "a");
fprintf(log, "boot\r\n");
fclose(log);

fat12_posix_detach();                           /* closes files left open */
fat12_usb_msc_unmount(&fs);
```

`pico_fat12_posix` replaces the SDK's weak newlib stubs. Descriptors 0, 1
and 2 stay on the console. One volume at a time. Without one, calls fail
with `ENODEV`.

| Header | Functions |
|---|---|
| `<stdio.h>` | `fopen`, `fclose`, `fread`, `fwrite`, `fprintf`, `fgets`, `fseek`, `ftell`, `fflush`, `remove`, `rename` and the rest of stdio |
| `<fcntl.h>`, `<unistd.h>` | `open`, `close`, `read`, `write`, `lseek`, `fsync`, `ftruncate`, `truncate`, `unlink`, `rmdir`, `chdir`, `getcwd`, `isatty` |
| `<sys/stat.h>` | `stat`, `fstat`, `mkdir` |
| `<dirent.h>` | `opendir`, `readdir`, `readdir_r`, `rewinddir`, `telldir`, `seekdir`, `closedir` |

| `open()` flag | Effect |
|---|---|
| `O_RDONLY`, `O_WRONLY`, `O_RDWR` | Access mode. A read or write the mode does not allow: `EBADF`. |
| `O_CREAT` | Create if absent. The mode argument is ignored. |
| `O_EXCL` | With `O_CREAT`: `EEXIST` if present. |
| `O_TRUNC` | With write access: cut to 0 bytes. |
| `O_APPEND` | Every write goes to the end. |
| `O_SYNC`, `O_DSYNC`, `O_RSYNC` | Each write reaches the device before it returns. |
| `O_DIRECTORY` | `EISDIR` for a directory, `ENOTDIR` for a file. Use `opendir()`. |
| `O_NONBLOCK`, `O_NOCTTY` | None. |

| Option | Default | |
|---|---|---|
| `FAT12_POSIX_MAX_FILES` | 4 | Files open at once. More: `EMFILE`. 40 bytes each. |
| `FAT12_POSIX_PATH_MAX` | 128 | Longest whole path with its NUL. Longer: `ENAMETOOLONG`. Three buffers of this size. |
| `FAT12_POSIX_MULTICORE` | 0 | 1: a mutex around the calls of this interface that use the volume or shared state. A `DIR` is for one core. |

* Names are 8.3. Any other name: `EINVAL`.
* Paths: `/` or `\` separates. `.`, `..` and a current directory
  (`chdir()`) are handled here. `getcwd()` and `readdir()` give upper case,
  as stored.
* A path ending in `/` or `.` must name a directory: `ENOTDIR`.
* `lseek()` past the end is allowed. The next write of one byte or more
  fills the gap with zeros. If the gap does not fit, the file keeps its
  size: `ENOSPC`.
* `stat()` first syncs the files open for writing, so it gives their size
  as written.
* Call `fclose()` on every `FILE` before `fat12_posix_detach()`: descriptor
  numbers are given out again after the next attach. A `DIR` left open
  gives `EBADF`.
* `rename()` replaces an existing file, or an empty directory with a
  directory.
* `st_mtime` is the FAT timestamp read as UTC. `fat12_mount()`'s clock
  sets it.
* `opendir()` takes 80 bytes from the heap, freed by `closedir()`. Nothing
  else here allocates; newlib's `FILE` buffers do.
* 6.9 KB of code on Cortex-M33.

Differences from POSIX that remain:

| Call | Difference |
|---|---|
| `open` | A file open for writing cannot be opened again, nor a file open for reading opened for writing: `EBUSY`. |
| `unlink`, `rename`, `truncate` | A file open on a descriptor is refused: `EBUSY`. |
| `rmdir`, `rename` | A directory with a `DIR` open on it, the current directory and those above it are refused: `EBUSY`. |
| `rename` | A directory cannot move to another directory: `EINVAL`. |
| `rename` | A read-only target is not replaced: `EACCES`. |
| `rename` | Onto an existing name: the target is removed, then the source renamed. A power cut between the two leaves only the old name. |
| `link` | `EMLINK`. No `symlink`, `chmod`, `chown`, `utime`, `dup`, `fcntl`. |
| `readdir` | No `.` and `..` entries. `d_ino` is 0. |
| `fstat` | Size and type only: no times. |
| `stat` | No owner or inode. The read-only attribute clears the write bits. |

The `EBUSY` checks cover descriptors of this interface only. A file opened
with `fat12_open()` directly is not seen: do not mix the two on one file.

`FAT12_POSIX_MULTICORE=1` lets both cores make the descriptor, name and
directory calls. Two cores may write one descriptor; each `write()` lands
whole.

* `fat12_*()` calls made directly are not covered.
* newlib's stdio has no lock in an SDK build. Never call `fopen()` or
  `fclose()` on both cores at once, and keep each `FILE` to one core.
* `errno` is shared by the cores.

## Sharing the disk with the USB host

The host caches what it reads and does not expect the disk to change
underneath it, so the two never use it at once:

* `fat12_usb_msc_mount()` ejects the disk from the host - it sees the
  medium go, as if a card were pulled - after writing back what the host
  wrote.
* `fat12_usb_msc_unmount()` writes everything back and inserts the disk
  again, with the write protection it had. The host is told the medium
  changed (UNIT ATTENTION) and reads it afresh.

Keep the mount short, and unmount the disk on the host first where
possible: files it has open vanish. A disk the host had ejected stays
ejected. Blocks go through the flash disk's own sector cache and its
`flash_safe_execute()` writes, so the rules of lib_pico_usb's flash disk
apply: flash writes stop interrupts on that core for the erase, and a core
launched by the application must call `flash_safe_execute_core_init()`.

With write protection on (`usb_msc_set_read_only()`), the host can only
read; the Pico still writes through this library.

The flash disk writes back a whole 4 KB sector (8 blocks) at a time: erase,
then program. A power cut in between loses all 8 blocks, whichever files
they belong to. The first sector holds the boot block and the start of
both FATs, so losing it can leave the disk unreadable until it is
reformatted. Keep files that must survive elsewhere, or keep a copy.

## Other block devices

```c
static bool my_read(void *context, uint32_t lba, uint8_t *buf);          /* 512 bytes */
static bool my_write(void *context, uint32_t lba, const uint8_t *data);
static bool my_sync(void *context);                                      /* may be NULL */

fat12_device_t device = { my_read, my_write, my_sync, &my_card, MY_CARD_BLOCKS };
fat12_volume_t volume;

fat12_mount(&volume, &device, NULL);
```

The last field is the device's size in blocks: a boot block claiming
more is refused with `FAT12_NOT_FAT12`. 0 skips the check.

The volume must already be formatted FAT12: lib_pico_usb's flash disk
formats itself when blank, and `mkfs.fat -F 12` makes one on a PC.

## Timestamps

New and written entries are stamped from a clock given to the mount, a
function returning `fat12_timestamp(year, month, day, hour, minute,
second)`; with NULL they are 1 January 1980.

## Behaviour worth knowing

* A file's size and clusters reach its directory entry on `fat12_close()`
  or `fat12_file_sync()`; close files before unmounting.
* The root directory has a fixed number of entries (512 on lib_pico_usb's
  disk, one of them the volume label): `FAT12_DIRECTORY_FULL`.
  Subdirectories grow.
* `fat12_seek()` goes no further than the end of the file.
* `fat12_truncate()` writes the new size to the entry before it frees the
  clusters past it.
* A directory may be renamed in place but not moved; a file may be moved.
* Writes are ordered so that a power cut leaves something `fsck` can mend:
  an entry goes before its clusters are freed, and a directory's cluster
  is ready before the entry that points to it.
* Moving a file to another directory writes the new entry before
  removing the old one. A power cut in between leaves two entries sharing
  one chain, which `fsck` reports as cross-linked; the other order could
  lose the file.
* A damaged chain (one that loops or leaves the disk) gives
  `FAT12_CORRUPT` rather than a hang.

## Example

`examples/flash_files`: the board is a USB disk and a serial port. Each
boot it counts itself in `BOOTS.TXT` and logs a line in `LOGS/BOOT.LOG`.
From the console it lists the disk the way MS-DOS 6 `DIR /S` does,
appends, shows and removes files, puts the disk back after the host
ejected it, and toggles the host's write protection. The console prints a
line when the host ejects the disk. The LED shows what the device sees of
the host: on when configured, a slow blink while the bus is suspended, a
fast blink while not configured. `-DCONSOLE=uart` moves the console to
the board's default UART (GP0 TX, GP1 RX on most boards); the device is
then the disk alone, with product id 0x0018. It needs lib_pico_usb_Preview
(main), cloned beside this repository or given with
`-DLIB_PICO_USB_PATH=...`:

```sh
cd examples/flash_files
cmake -B build -DPICO_BOARD=pimoroni_tiny2350 -DPICO_DEFAULT_LED_PIN_INVERTED=1
cmake --build build
```

Size: 70 KB of flash and 16 KB of RAM on RP2040, 63 KB and 17 KB on RP2350.

VS Code: open `examples/flash_files` or `examples/c_library` as a folder
with the Raspberry Pi Pico extension. lib_pico_usb_Preview must be cloned
beside this repository.

`examples/c_library`: the same disk through the C library. Each boot
appends a line to `LOGS/BOOT.LOG` with `fopen()` and `fprintf()`, then
lists the directory with `opendir()` on the default UART. Built the same
way. Size: 69 KB of flash and 15 KB of RAM on RP2040, 62 KB and 15 KB on
RP2350.

## Tests

```sh
LIB_PICO_USB=path/to/lib_pico_usb_Preview test/host/run.sh
test/posix/run.sh
test/emulator/run.sh path/to/RP2350-Emulator [path/to/pico-sdk]
```

Each ends with `all passed`.

The library is judged by other FAT code rather than by reading back its
own writes. `run.sh` makes images with `mkfs.fat` (64 KB to 8 MB, and a
FAT16 one that must be refused) and with lib_pico_usb's own formatter, and
writes files with long names, a subdirectory and a read-only attribute with
mtools. The tests then write, append, overwrite, truncate, rename, move,
remove, fill the disk and the root directory, and grow a subdirectory past
a cluster; every image they write must pass `fsck.fat` with nothing to say,
and every file must read back byte for byte with mtools. Writes are also
made to fail at every possible point, and a looping chain is planted.
With `LIB_PICO_USB`, the USB adapter runs on lib_pico_usb's real mass
storage driver and simulated controller, with the test acting as host: it
sees the disk go and come back, then reads the whole disk over SCSI for
`fsck.fat` and mtools. Everything runs under AddressSanitizer and UBSan.

Fourteen faults were put into the library one at a time to check that the
tests notice; all were caught. One - a rename leaving long-name entries -
was caught only after `fsck.fat` warnings were treated as failures, since
it reports that one without failing.

`test/posix/run.sh` builds the C library interface for the host, its
functions renamed (`open` becomes `pico_open`): `open()` flags, errno
values, files open twice, offsets past the end and an extension that does
not fit, `stat`, `rename` onto files and directories, paths ending in `/`
or `.`, names spelt two ways, the current directory, directories in use,
listings, truncation, a full volume, detach with files and a `DIR` open. It runs on a 2 MB and an 8 MB image, which
must then pass `fsck.fat` with nothing to say.

`test/emulator/run.sh` builds Pico 2 firmware with
`FAT12_POSIX_MULTICORE=1` and runs it on
[RP2350-Emulator](https://github.com/Serialcomms/RP2350-Emulator):
newlib's `fopen()`, `fprintf()`, `fgets()`, `fseek()`, `stat()`,
`rename()`, `opendir()`, `truncate()` and `remove()` on a volume in RAM.
Both cores then use `open`, `write`, `stat`, `rename`, `opendir`, `unlink`,
`mkdir` and `rmdir` at once, each in its own directory, and append to one
shared descriptor. `FIRMWARE_OPTIONS=-DFAT12_POSIX_MULTICORE=0` shows that
stage failing without the mutex. It needs `arm-none-eabi-gcc`.

Needs `cc`, `dosfstools` and `mtools`; the adapter test also needs the Pico
SDK's register headers (`PICO_SDK_PATH`).

## Licence

BSD-3-Clause, see [LICENSE](LICENSE).
