#!/bin/bash
#
# pico_fat12_posix under newlib: builds test/emulator for a Pico 2 and runs
# it on the RP2350 emulator (github.com/Serialcomms/RP2350-Emulator).
#
# Usage: test/emulator/run.sh path/to/RP2350-Emulator [path/to/pico-sdk]
# Needs:  cmake, arm-none-eabi-gcc, cc
# FIRMWARE_OPTIONS=-DFAT12_POSIX_MULTICORE=0 builds without the mutex: the
# two-core stage must then fail.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
EMULATOR=${1:?usage: run.sh path/to/RP2350-Emulator [path/to/pico-sdk]}
export PICO_SDK_PATH=${2:-${PICO_SDK_PATH:-$HOME/pico-sdk}}
WORK=${TMPDIR:-/tmp}/lib_pico_fat12_emulator

mkdir -p "$WORK"

cmake -S "$EMULATOR" -B "$WORK/emulator" -DCMAKE_BUILD_TYPE=Release -DRP2350_EMU_TESTS=OFF > /dev/null
cmake --build "$WORK/emulator" -j --target rp2350emu > /dev/null

cmake -S "$HERE" -B "$WORK/firmware" -DPICO_BOARD=pico2 $FIRMWARE_OPTIONS > "$WORK/configure.log" 2>&1 || { cat "$WORK/configure.log"; exit 1; }
cmake --build "$WORK/firmware" -j > "$WORK/build.log" 2>&1 || { tail -30 "$WORK/build.log"; exit 1; }
grep -E 'FLASH:|RAM:' "$WORK/build.log" || true

if "$WORK/emulator/rp2350emu" --timeout-ms 20000 --expect "ALL PASS" "$WORK/firmware/fat12_posix_test.elf" \
        > "$WORK/console.log" 2>&1; then
    sed 's/^/  /' "$WORK/console.log"
    echo
    echo "all passed"
else
    sed 's/^/  /' "$WORK/console.log"
    echo "FAILED"
    exit 1
fi
