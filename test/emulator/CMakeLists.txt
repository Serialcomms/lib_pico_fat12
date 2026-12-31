# Test firmware for pico_fat12_posix on the RP2350 emulator: newlib's own
# file functions on a FAT12 volume in RAM. See run.sh.

cmake_minimum_required(VERSION 3.13)

set(CMAKE_C_STANDARD 11)
set(PICO_BOARD pico2 CACHE STRING "Board type")

include(pico_sdk_import.cmake)

project(fat12_posix_test C CXX ASM)

if (PICO_SDK_VERSION_STRING VERSION_LESS "2.3.1")
    message(FATAL_ERROR "Pico SDK 2.3.1 or later required, found ${PICO_SDK_VERSION_STRING}")
endif()

pico_sdk_init()

add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../.. lib_pico_fat12)

add_executable(fat12_posix_test main.c)

target_compile_options(fat12_posix_test PRIVATE -Wall -Wextra)
set(FAT12_POSIX_MULTICORE 1 CACHE STRING "0 shows what the two-core test catches")
target_compile_definitions(fat12_posix_test PRIVATE FAT12_POSIX_MULTICORE=${FAT12_POSIX_MULTICORE})
target_link_libraries(fat12_posix_test pico_stdlib pico_multicore pico_fat12_posix)
target_link_options(fat12_posix_test PRIVATE "-Wl,--print-memory-usage")

pico_enable_stdio_uart(fat12_posix_test 1)
pico_enable_stdio_usb(fat12_posix_test 0)
pico_add_extra_outputs(fat12_posix_test)
