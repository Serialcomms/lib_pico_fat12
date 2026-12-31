#!/bin/bash
#
# Tests of lib_pico_fat12 through the C library interface (pico_fat12_posix),
# on a PC, over a disk image in memory. Run on a 2 MB and an 8 MB volume;
# each image is then checked with fsck.fat.
#
# The library's POSIX functions would replace the host C library's own
# (open, rename, opendir, ...), so they are renamed with -D for this build.
# _FORTIFY_SOURCE is off: its inline getcwd() would call the host's own.
#
# Usage: test/posix/run.sh
# Needs:  cc, mkfs.fat and fsck.fat (dosfstools)

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT="$HERE/../.."
WORK=${TMPDIR:-/tmp}/lib_pico_fat12_posix_test
BIN="$WORK/posix_test"

for tool in mkfs.fat fsck.fat; do
    command -v "$tool" >/dev/null || { echo "needs $tool (dosfstools)"; exit 2; }
done

RENAME="-D_open=pico_open -D_close=pico_close -D_read=pico_read -D_write=pico_write
    -D_lseek=pico_lseek -D_fstat=pico_fstat -D_stat=pico_stat -D_isatty=pico_isatty
    -D_unlink=pico_unlink -D_link=pico_link -Drename=pico_rename -Dmkdir=pico_mkdir
    -Drmdir=pico_rmdir -Dfsync=pico_fsync -Dftruncate=pico_ftruncate -Dtruncate=pico_truncate
    -Dchdir=pico_chdir -Dgetcwd=pico_getcwd -Dopendir=pico_opendir -Dreaddir=pico_readdir
    -Dreaddir_r=pico_readdir_r -Drewinddir=pico_rewinddir -Dtelldir=pico_telldir
    -Dseekdir=pico_seekdir -Dclosedir=pico_closedir"

rm -rf "$WORK"
mkdir -p "$WORK"

# shellcheck disable=SC2086,SC2046  # the flag and source lists must split
cc -std=gnu11 -O1 -g -Wall -Wextra -Wshadow -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
    -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 -DFAT12_POSIX_MULTICORE=1 -DFAT12_POSIX_MAX_FILES=3 $RENAME \
    -I"$HERE/host" -I"$ROOT/include" -I"$ROOT/src/posix" -I"$ROOT/test/host" \
    "$ROOT/src/fat12.c" \
    $(ls "$ROOT"/src/posix/*.c | grep -v -e posix_lock.c -e posix_stdio.c) \
    "$HERE/posix_test.c" "$ROOT/test/host/ram_device.c" -o "$BIN"

mkfs.fat -C -F 12 "$WORK/fat12_2m.img" 2048 > /dev/null
mkfs.fat -C -F 12 "$WORK/fat12_8m.img" 8192 > /dev/null

"$BIN" "$WORK/fat12_2m.img" "$WORK/fat12_8m.img"

# Clean means status 0 and nothing said beyond the version and the summary
for image in "$WORK"/*.img; do
    if ! fsck.fat -n "$image" > "$image.fsck" 2>&1 \
            || grep -vqE '^fsck\.fat [0-9]|: [0-9]+ files, [0-9]+/[0-9]+ clusters$' "$image.fsck"; then
        cat "$image.fsck"
        echo "fsck.fat: $(basename "$image") is damaged"
        exit 1
    fi
    echo "$(basename "$image"): fsck.fat clean"
done

echo "all passed"
