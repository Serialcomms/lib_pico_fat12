# lib_pico_fat12 - a small FAT12 file system for the Pico SDK
#
#   add_subdirectory(path/to/lib_pico_fat12 lib_pico_fat12)
#   target_link_libraries(my_app pico_fat12)              # on any block device
#   target_link_libraries(my_app pico_fat12_usb_msc)      # on lib_pico_usb's flash disk
#
# pico_fat12_usb_msc exists only when lib_pico_usb's pico_usb_msc_flash
# target does, so add lib_pico_usb first.

cmake_minimum_required(VERSION 3.13)

if (NOT TARGET pico_fat12)

    add_library(pico_fat12 INTERFACE)

    target_sources(pico_fat12 INTERFACE
        ${CMAKE_CURRENT_LIST_DIR}/src/fat12.c
    )

    target_include_directories(pico_fat12 INTERFACE
        ${CMAKE_CURRENT_LIST_DIR}/include
    )

    if (TARGET pico_usb_msc_flash)
        add_library(pico_fat12_usb_msc INTERFACE)

        target_sources(pico_fat12_usb_msc INTERFACE
            ${CMAKE_CURRENT_LIST_DIR}/src/fat12_usb_msc.c
        )

        target_link_libraries(pico_fat12_usb_msc INTERFACE
            pico_fat12
            pico_usb_msc_flash
        )
    endif()

endif()
