# SPDX-License-Identifier: Apache-2.0
# Vendored from kyoro/mame-tts-esp32 1.1.0 (b64b9f338a13142d4c70a552a1a2b9105c8b3548).
# The built-in model tables (src/mame_models.c, src/models/) and the Arduino
# wrappers are left out: models are loaded from files instead.
file(GLOB sources "src/*.c" "src/*.cpp" "src/internal/*.cpp" "src/internal/*.S")
idf_component_register(SRCS ${sources} INCLUDE_DIRS "src" REQUIRES esp_timer PRIV_REQUIRES heap)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 $<$<COMPILE_LANGUAGE:CXX>:-fno-math-errno>)
if(NOT CONFIG_MAME_TTS_SIMD)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE MAME_TTS_NO_SIMD)
endif()
