set(nofrendo "$ENV{HU086_NOFRENDO_DIR}")
if(NOT EXISTS "${nofrendo}/src/nofrendo.c")
    message(FATAL_ERROR "Set HU086_NOFRENDO_DIR to a local clone of twtomato/ESP32-S3_Uno-nofrendo at f3df891e3099fb443c7d1de8a36fb1a0d24f880e")
endif()
find_package(Git REQUIRED)
execute_process(COMMAND ${GIT_EXECUTABLE} -C "${nofrendo}" rev-parse HEAD
    OUTPUT_VARIABLE revision OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
if(NOT revision STREQUAL "f3df891e3099fb443c7d1de8a36fb1a0d24f880e")
    message(FATAL_ERROR "Unsupported Nofrendo revision")
endif()
set(dependencies esp_lcd esp_driver_spi esp_driver_gpio esp_driver_i2s esp_driver_sdmmc
    esp_timer fatfs sdmmc app_update spi_flash esp_psram hu086_boot)
if(CMAKE_BUILD_EARLY_EXPANSION)
    idf_component_register(REQUIRES ${dependencies})
    return()
endif()
set(prepared "${CMAKE_BINARY_DIR}/nofrendo")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/../prepare_nofrendo.py")
execute_process(COMMAND "${PYTHON}" "${CMAKE_CURRENT_LIST_DIR}/../prepare_nofrendo.py"
    "${nofrendo}" "${prepared}" COMMAND_ERROR_IS_FATAL ANY)
file(GLOB_RECURSE core "${prepared}/*.c")
list(REMOVE_ITEM core "${prepared}/config.c")
idf_component_register(SRCS "main.c" "osd_port.c" "rom_files.c" ${core}
    INCLUDE_DIRS "." "${prepared}"
    REQUIRES ${dependencies})
set_source_files_properties(${core} PROPERTIES COMPILE_DEFINITIONS "fopen=hu086_nes_fopen")
target_compile_options(${COMPONENT_LIB} PRIVATE -include "${CMAKE_CURRENT_LIST_DIR}/nofrendo_compat.h")
