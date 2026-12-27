cmake_minimum_required(VERSION 3.16)
set(IDF_TARGET esp32s3)
set(COMPONENTS main)
set(HU086_NES_STANDALONE ON)
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../components/hu086_boot")
set(SDKCONFIG "${CMAKE_BINARY_DIR}/sdkconfig" CACHE FILEPATH "Local launcher build configuration")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(hu086-nes-launcher VERSION 0.1.0)
add_custom_target(hu086_check_image_size ALL
    COMMAND "${PYTHON}" -c "from pathlib import Path; import sys; size=Path(sys.argv[1]).stat().st_size; print('HU-086 signed launcher image:', size, 'bytes; slot limit with guard:', 0x7f000); sys.exit(0 if 0 < size <= 0x7f000 else 'HU-086 launcher exceeds the proposed 512 KiB slot')" "${CMAKE_BINARY_DIR}/hu086-nes-launcher.bin"
    DEPENDS gen_project_binary VERBATIM)
add_custom_target(hu086_refuse_flash
    COMMAND ${CMAKE_COMMAND} -E echo "Offline HU-086 prototype: flashing requires a separately reviewed layout and explicit approval."
    COMMAND ${CMAKE_COMMAND} -E false)
foreach(target flash app-flash bootloader-flash partition-table-flash erase-flash)
    if(TARGET ${target})
        add_dependencies(${target} hu086_refuse_flash)
    endif()
endforeach()
