#!/bin/bash
#
# Host tests for lib_pico_fat12, judged by other FAT code: images are made
# with mkfs.fat and mtools, the tests run against them, and every image the
# library wrote is then checked with fsck.fat and read back with mtools.
#
# Usage: test/host/run.sh
# Needs:  cc, mkfs.fat and fsck.fat (dosfstools), mtools
# Optional: LIB_PICO_USB=path/to/lib_pico_usb_Preview, to test on a disk
#           formatted by lib_pico_usb's flash disk as well
#           PICO_SDK_PATH, for the register headers that build needs

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT="$HERE/../.."
WORK=${TMPDIR:-/tmp}/lib_pico_fat12_test
BIN="$WORK/test_fat12"
export MTOOLS_SKIP_CHECK=1

for tool in mkfs.fat fsck.fat mcopy mdir mattrib mmd; do
    command -v "$tool" >/dev/null || { echo "needs $tool (dosfstools, mtools)"; exit 2; }
done

rm -rf "$WORK"
mkdir -p "$WORK/src" "$WORK/out"

# ---- images ----
mkfs.fat -C -F 12 -r 64 -n "SMALL" -i 1234ABCD "$WORK/fat12_64k.img" 64 >/dev/null
mkfs.fat -C -F 12 -s 1 -r 512 "$WORK/fat12_512k.img" 512 >/dev/null
mkfs.fat -C -F 12 "$WORK/fat12_2m.img" 2048 >/dev/null
mkfs.fat -C -F 12 "$WORK/fat12_8m.img" 8192 >/dev/null
mkfs.fat -C -F 16 "$WORK/fat16_16m.img" 16384 >/dev/null

# ---- what a host writes: long names, a subdirectory, a read-only file ----
cp "$WORK/fat12_512k.img" "$WORK/host.img"
printf 'short file\n' > "$WORK/src/short.txt"
head -c 3000 /dev/urandom > "$WORK/src/Long File Name.txt"
head -c 9000 /dev/urandom > "$WORK/src/Report 2026.txt"
printf 'do not touch\n' > "$WORK/src/locked.txt"
mcopy -i "$WORK/host.img" "$WORK/src/short.txt" ::SHORT.TXT
mcopy -i "$WORK/host.img" "$WORK/src/Long File Name.txt" "::Long File Name.txt"
mmd -i "$WORK/host.img" "::My Documents"
mcopy -i "$WORK/host.img" "$WORK/src/Report 2026.txt" "::My Documents/Report 2026.txt"
mcopy -i "$WORK/host.img" "$WORK/src/locked.txt" ::LOCKED.TXT
mattrib -i "$WORK/host.img" +r ::LOCKED.TXT

# ---- optionally, a disk formatted by lib_pico_usb's flash disk ----
if [ -n "$LIB_PICO_USB" ] && [ -d "$LIB_PICO_USB/lib_pico_usb" ]; then
    SDK=${PICO_SDK_PATH:-$HOME/pico-sdk}
    USB="$LIB_PICO_USB/lib_pico_usb"
    cc -std=gnu11 -O1 -DPICO_USB_HOST_TEST=1 -DFAKE_FLASH_SIZE="(16u*1024u*1024u)" \
        -I"$USB/include" -I"$USB/core" -I"$USB/msc" \
        -I"$LIB_PICO_USB/test/host" -I"$LIB_PICO_USB/test/host/stubs" \
        -I"$SDK/src/rp2040/hardware_regs/include" -I"$SDK/src/rp2040/hardware_structs/include" \
        "$USB/msc/usb_msc_flash.c" "$LIB_PICO_USB/test/host/msc_flash_fake.c" "$HERE/pico_usb_image.c" \
        -o "$WORK/pico_usb_image"
    "$WORK/pico_usb_image" "$WORK/pico_usb.img"
fi

# ---- the tests ----
cc -std=gnu11 -g -O0 -Wall -Wextra -Wshadow -Wconversion -Wno-sign-conversion \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I"$ROOT/include" "$ROOT/src/fat12.c" "$HERE/ram_device.c" "$HERE/test_fat12.c" -o "$BIN"

status=0
"$BIN" "$WORK" || status=$?

# ---- fat12_usb_msc on lib_pico_usb's real driver, simulated controller ----
if [ -n "$USB" ]; then
    cc -std=gnu11 -g -O0 -Wall -Wextra -Wno-unused-parameter \
        -fsanitize=address,undefined -fno-omit-frame-pointer \
        -DPICO_USB_HOST_TEST=1 -DPICO_USB_MAX_CLASS_INSTANCES=2 \
        -I"$ROOT/include" -I"$USB/include" -I"$USB/core" -I"$USB/msc" \
        -I"$LIB_PICO_USB/test/host" -I"$LIB_PICO_USB/test/host/stubs" \
        -I"$SDK/src/rp2040/hardware_regs/include" -I"$SDK/src/rp2040/hardware_structs/include" \
        "$USB"/core/*.c "$USB/msc/usb_msc.c" "$USB/msc/usb_msc_flash.c" \
        "$LIB_PICO_USB/test/host/usb_host_mock.c" "$LIB_PICO_USB/test/host/async_context_fake.c" \
        "$LIB_PICO_USB/test/host/msc_flash_fake.c" \
        "$ROOT/src/fat12.c" "$ROOT/src/fat12_usb_msc.c" "$HERE/test_usb_msc.c" -o "$WORK/test_usb_msc"
    "$WORK/test_usb_msc" "$WORK" || status=$?
else
    echo "note: LIB_PICO_USB not given, so fat12_usb_msc is not tested"
fi

# ---- what fsck.fat and mtools make of the results ----
echo
echo "== checked by fsck.fat and mtools"
failed=0

# Clean means status 0 and nothing said beyond the version and the summary:
# some findings, such as a long name whose checksum no longer matches,
# are reported without failing the run
fsck_clean() {
    if fsck.fat -n "$1" > "$WORK/fsck.log" 2>&1 \
            && ! grep -vqE '^fsck\.fat [0-9]|: [0-9]+ files, [0-9]+/[0-9]+ clusters$' "$WORK/fsck.log"; then
        echo "  pass  fsck.fat: $(basename "$1")"
    else
        echo "  FAIL  fsck.fat: $(basename "$1")"
        sed 's/^/        /' "$WORK/fsck.log"
        failed=$((failed + 1))
    fi
}

# Each expected file, read back from the image by mtools
mtools_match() {
    image=$1
    name=$(basename "$image")
    count=0
    bad=0

    while IFS= read -r -d '' expected; do
        fat_path=${expected#"$WORK/expect/$name/"}
        rm -f "$WORK/got"
        if ! mcopy -n -i "$image" "::$fat_path" "$WORK/got" 2>/dev/null || ! cmp -s "$expected" "$WORK/got"; then
            echo "  FAIL  mtools: $name $fat_path differs"
            bad=$((bad + 1))
        fi
        count=$((count + 1))
    done < <(find "$WORK/expect/$name" -type f -print0 2>/dev/null)

    if [ "$count" -eq 0 ]; then
        echo "  FAIL  mtools: nothing expected on $name"
        bad=1
    elif [ "$bad" -eq 0 ]; then
        echo "  pass  mtools: $count files on $name match"
    fi
    failed=$((failed + bad))
}

absent() {
    if mdir -i "$1" "::$2" >/dev/null 2>&1; then
        echo "  FAIL  mtools: $2 still on $(basename "$1")"
        failed=$((failed + 1))
    else
        echo "  pass  mtools: $2 gone from $(basename "$1")"
    fi
}

for image in "$WORK"/out/*.img; do
    fsck_clean "$image"
done

if [ -f "$WORK/out/usb_msc_after.img" ]; then
    mtools_match "$WORK/out/usb_msc_after.img"
fi

for image in "$WORK"/out/written_*.img; do
    mtools_match "$image"
    absent "$image" GONE.TXT
    absent "$image" TMP
    absent "$image" OLD.TXT
done

# Removing the long-named file took its long-name entries; fsck.fat above
# reports orphans, and mtools no longer lists the long name
absent "$WORK/out/host_after.img" "Long File Name.txt"
if mdir -i "$WORK/out/host_after.img" "::My Documents" 2>/dev/null | grep -q "REPORT   TXT"; then
    echo "  pass  mtools: renamed REPORT.TXT listed"
else
    echo "  FAIL  mtools: renamed REPORT.TXT not listed"
    failed=$((failed + 1))
fi

echo
if [ "$status" -ne 0 ] || [ "$failed" -ne 0 ]; then
    echo "FAILED ($failed tool checks)"
    exit 1
fi
echo "all passed"
