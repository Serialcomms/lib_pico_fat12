# lib_pico_fat12

A small FAT12 file system for the Raspberry Pi Pico C SDK: files and
directories with 8.3 names on any 512-byte block device, and an adapter for
the flash disk of [lib_pico_usb](https://github.com/Serialcomms/lib_pico_usb_Preview),
so that a Pico can write files on the disk it shows a USB host.

* 8.3 names; lower case accepted, stored upper case. Files a host gave long
  names are reached by their short alias (`README~1.TXT`); their long-name
  entries are skipped in listings and removed with the file.
* Subdirectories: `mkdir`, `rmdir`, listing, paths with `/`.
* Open, read, write, seek, append, truncate, remove, rename (a file may move
  between directories), stat, free space, volume label and serial number.
* No allocation. One 512-byte block buffer per volume, shared by every open
  file and directory: a volume is about 580 bytes, a file 32.
* About 5 KB of code (5.1 KB on Cortex-M0+, 5.0 KB on Cortex-M33).
* Not thread-safe: use a volume from one thread at a time.

## Use

```cmake
add_subdirectory(path/to/lib_pico_usb_Preview/lib_pico_usb lib_pico_usb)   # first
add_subdirectory(path/to/lib_pico_fat12 lib_pico_fat12)
target_link_libraries(my_app pico_fat12_usb_msc)     # or pico_fat12 on a device of your own
```

```c
#include "fat12/fat12_usb_msc.h"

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

Size: 68 KB of flash and 17 KB of RAM on RP2040, 61 KB and 17 KB on RP2350.

## Tests

```sh
LIB_PICO_USB=path/to/lib_pico_usb_Preview test/host/run.sh
```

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

Needs `cc`, `dosfstools` and `mtools`; the adapter test also needs the Pico
SDK's register headers (`PICO_SDK_PATH`).

## Licence

BSD-3-Clause, see [LICENSE](LICENSE).
