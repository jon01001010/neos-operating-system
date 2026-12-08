# NEos on the ESP32-S3 watch (Waveshare ESP32-S3-Touch-AMOLED-2.06).
# The NEos sources are the repo's own (kernel/, nb/, host/, shell/),
# compiled in place by components/neos_core; components/neos_port holds
# what differs from the Pi.
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# The watch and QEMU builds pull different components (the board
# package, or QEMU's panel): each keeps its own lock file, so building
# one does not rewrite the other's.
if(SDKCONFIG_DEFAULTS MATCHES "qemu")
    idf_build_set_property(DEPENDENCIES_LOCK ${CMAKE_CURRENT_LIST_DIR}/dependencies.lock.qemu)
endif()
project(neos_watch)

# The neosfs partition's image (the modules), made at every build and
# flashed with the firmware (also part of the merged image).
set(NEOSFS_IMG ${CMAKE_BINARY_DIR}/neosfs.img)
file(STRINGS ${CMAKE_CURRENT_LIST_DIR}/watch_modules.txt NEOS_MODS REGEX "^modules/")
list(TRANSFORM NEOS_MODS PREPEND ${CMAKE_CURRENT_LIST_DIR}/../../../)
add_custom_command(OUTPUT ${NEOSFS_IMG}
    COMMAND python3 ${CMAKE_CURRENT_LIST_DIR}/tools/mkneosfs.py ${NEOSFS_IMG} 0x600000
            ${CMAKE_CURRENT_LIST_DIR}/watch_modules.txt ${CMAKE_CURRENT_LIST_DIR}/../../..
    DEPENDS ${NEOS_MODS} ${CMAKE_CURRENT_LIST_DIR}/watch_modules.txt
            ${CMAKE_CURRENT_LIST_DIR}/tools/mkneosfs.py
    VERBATIM)
add_custom_target(neosfs_img ALL DEPENDS ${NEOSFS_IMG})
esptool_py_flash_to_partition(flash "neosfs" "${NEOSFS_IMG}")
add_dependencies(flash neosfs_img)

