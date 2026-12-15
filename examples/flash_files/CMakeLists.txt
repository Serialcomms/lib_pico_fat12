# Generated Cmake Pico project file

cmake_minimum_required(VERSION 3.13)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# == DO NOT EDIT THE FOLLOWING LINES for the Raspberry Pi Pico VS Code Extension to work ==
if(WIN32)
    set(USERHOME $ENV{USERPROFILE})
else()
    set(USERHOME $ENV{HOME})
endif()
set(sdkVersion 2.3.1)
set(toolchainVersion 15_2_Rel1)
set(picotoolVersion 2.3.0)
set(picoVscode ${USERHOME}/.pico-sdk/cmake/pico-vscode.cmake)
if (EXISTS ${picoVscode})
    include(${picoVscode})
endif()
# ====================================================================================

# pico, pico_w, pico2, pico2_w, pimoroni_tiny2350, pimoroni_pico_plus2_rp2350 ...
set(PICO_BOARD pico CACHE STRING "Board type")

# lib_pico_usb replaces TinyUSB
set(SKIP_TINYUSB 1)

include(pico_sdk_import.cmake)

project(flash_files C CXX ASM)

pico_sdk_init()

# lib_pico_usb_Preview (main, with the flash disk), cloned beside this
# repository unless given
set(LIB_PICO_USB_PATH "${CMAKE_CURRENT_LIST_DIR}/../../../lib_pico_usb_Preview"
    CACHE PATH "lib_pico_usb_Preview checkout")

if (NOT EXISTS "${LIB_PICO_USB_PATH}/lib_pico_usb/msc/usb_msc_flash.c")
    message(FATAL_ERROR "flash_files needs lib_pico_usb_Preview with the flash disk (main): "
                        "-DLIB_PICO_USB_PATH=path/to/lib_pico_usb_Preview")
endif()

add_executable(flash_files main.c)

pico_set_program_name(flash_files "flash_files")
pico_set_program_version(flash_files "0.1")

# The console: a CDC serial port beside the disk, through lib_pico_usb's
# stdio binding, or the SDK's UART stdio (the board's default UART), with
# the device then the disk alone. The UART build has its own product id:
# a different set of interfaces under one id confuses Windows' cache.
set(CONSOLE "usb" CACHE STRING "Console: usb (CDC serial port) or uart (default UART)")
set_property(CACHE CONSOLE PROPERTY STRINGS usb uart)
pico_enable_stdio_usb(flash_files 0)
if (CONSOLE STREQUAL "uart")
    pico_enable_stdio_uart(flash_files 1)
    set(CONSOLE_UART 1)
    set(PRODUCT_ID 0x0018)
elseif (CONSOLE STREQUAL "usb")
    pico_enable_stdio_uart(flash_files 0)
    set(CONSOLE_UART 0)
    set(PRODUCT_ID 0x0016)
else()
    message(FATAL_ERROR "CONSOLE must be usb or uart, not '${CONSOLE}'")
endif()

# lib_pico_usb first: lib_pico_fat12 offers its USB adapter only if the
# flash disk target exists
add_subdirectory(${LIB_PICO_USB_PATH}/lib_pico_usb lib_pico_usb)
add_subdirectory(../.. lib_pico_fat12)

target_link_libraries(flash_files
    pico_stdlib
    pico_unique_id
    pico_fat12_usb_msc
)
if (NOT CONSOLE_UART)
    target_link_libraries(flash_files pico_usb_cdc)
endif()

# bcdDevice. Bump it to get past a failure Windows has cached for these IDs.
set(DEVICE_VERSION "0x0100" CACHE STRING "USB bcdDevice; bump to get past a cached Windows failure")

# Two class instances at most: CDC and MSC
target_compile_definitions(flash_files PRIVATE
    DEVICE_VERSION=${DEVICE_VERSION}
    PRODUCT_ID=${PRODUCT_ID}
    CONSOLE_UART=${CONSOLE_UART}
    PICO_USB_MAX_CLASS_INSTANCES=2
)

# For boards whose header omits it, such as the Pimoroni Tiny 2350:
#   cmake -DPICO_BOARD=pimoroni_tiny2350 -DPICO_DEFAULT_LED_PIN_INVERTED=1 ...
if (DEFINED PICO_DEFAULT_LED_PIN_INVERTED)
    target_compile_definitions(flash_files PRIVATE PICO_DEFAULT_LED_PIN_INVERTED=${PICO_DEFAULT_LED_PIN_INVERTED})
endif()

# Git commit for the banner, regenerated at every build
set(BUILD_VERSION_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
set(BUILD_VERSION_HEADER ${BUILD_VERSION_DIR}/build_version.h)

add_custom_target(flash_files_version
    COMMAND ${CMAKE_COMMAND} -E make_directory ${BUILD_VERSION_DIR}
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_CURRENT_LIST_DIR}
            -DOUTPUT_FILE=${BUILD_VERSION_HEADER} -P ${CMAKE_CURRENT_LIST_DIR}/git_version.cmake
    BYPRODUCTS ${BUILD_VERSION_HEADER}
    COMMENT "Recording git commit in build_version.h"
)
add_dependencies(flash_files flash_files_version)
target_include_directories(flash_files PRIVATE ${BUILD_VERSION_DIR})

# Show flash and RAM use at the end of the link
target_link_options(flash_files PRIVATE "-Wl,--print-memory-usage")

pico_add_extra_outputs(flash_files)

# A copy of the .uf2 with a version suffix, also shown on the banner
set(UF2_VERSION "V01" CACHE STRING "Suffix added to a copy of the .uf2")
target_compile_definitions(flash_files PRIVATE UF2_VERSION="${UF2_VERSION}")

add_custom_command(TARGET flash_files POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy
            $<TARGET_FILE_DIR:flash_files>/flash_files.uf2
            $<TARGET_FILE_DIR:flash_files>/flash_files_${UF2_VERSION}.uf2
    COMMENT "Copying flash_files.uf2 to flash_files_${UF2_VERSION}.uf2"
)
