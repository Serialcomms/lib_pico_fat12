# lib_pico_fat12 example: the C library's own file functions on
# lib_pico_usb's flash disk. Console on the board's default UART.
#
#   cmake -B build -DPICO_BOARD=pico2 [-DLIB_PICO_USB_PATH=path/to/lib_pico_usb_Preview]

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
set(picotoolVersion 2.3.1)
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

project(c_library C CXX ASM)

if (PICO_SDK_VERSION_STRING VERSION_LESS "2.3.1")
    message(FATAL_ERROR "Pico SDK 2.3.1 or later required, found ${PICO_SDK_VERSION_STRING}")
endif()

pico_sdk_init()

set(LIB_PICO_USB_PATH "${CMAKE_CURRENT_LIST_DIR}/../../../lib_pico_usb_Preview"
    CACHE PATH "lib_pico_usb_Preview checkout")

if (NOT EXISTS "${LIB_PICO_USB_PATH}/lib_pico_usb/msc/usb_msc_flash.c")
    message(FATAL_ERROR "c_library needs lib_pico_usb_Preview with the flash disk (main): "
                        "-DLIB_PICO_USB_PATH=path/to/lib_pico_usb_Preview")
endif()

# lib_pico_usb first: lib_pico_fat12 offers its USB adapter only if the
# flash disk target exists
add_subdirectory(${LIB_PICO_USB_PATH}/lib_pico_usb lib_pico_usb)
add_subdirectory(../.. lib_pico_fat12)

add_executable(c_library main.c)

target_compile_options(c_library PRIVATE -Wall -Wextra)
target_compile_definitions(c_library PRIVATE PICO_USB_MAX_CLASS_INSTANCES=1)
target_link_libraries(c_library
    pico_stdlib
    pico_unique_id
    pico_fat12_usb_msc
    pico_fat12_posix
)
target_link_options(c_library PRIVATE "-Wl,--print-memory-usage")

pico_enable_stdio_uart(c_library 1)
pico_enable_stdio_usb(c_library 0)
pico_add_extra_outputs(c_library)
