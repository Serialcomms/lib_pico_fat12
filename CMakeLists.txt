# lib_pico_fat12 - a small FAT12 file system for the Pico SDK
#
#   add_subdirectory(path/to/lib_pico_fat12 lib_pico_fat12)
#   target_link_libraries(my_app pico_fat12)              # on any block device
#   target_link_libraries(my_app pico_fat12_usb_msc)      # on lib_pico_usb's flash disk
#   target_link_libraries(my_app pico_fat12_posix)        # with either: fopen(), opendir() ...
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

    # fopen(), open(), opendir() and the rest of the C library on a volume:
    # these replace the SDK's weak newlib stubs
    add_library(pico_fat12_posix INTERFACE)

    target_sources(pico_fat12_posix INTERFACE
        ${CMAKE_CURRENT_LIST_DIR}/src/posix/posix_common.c
        ${CMAKE_CURRENT_LIST_DIR}/src/posix/posix_dirs.c
        ${CMAKE_CURRENT_LIST_DIR}/src/posix/posix_files.c
        ${CMAKE_CURRENT_LIST_DIR}/src/posix/posix_lock.c
        ${CMAKE_CURRENT_LIST_DIR}/src/posix/posix_names.c
        ${CMAKE_CURRENT_LIST_DIR}/src/posix/posix_paths.c
        ${CMAKE_CURRENT_LIST_DIR}/src/posix/posix_stdio.c
    )

    target_link_libraries(pico_fat12_posix INTERFACE
        pico_fat12
        pico_stdlib
        pico_sync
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
