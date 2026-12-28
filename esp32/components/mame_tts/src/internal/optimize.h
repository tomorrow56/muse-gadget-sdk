// SPDX-License-Identifier: Apache-2.0
// First in every source file: the engine for this chip, and the compiler options that matter.
#pragma once
#if defined(ESP_PLATFORM)
#include "sdkconfig.h"
#endif

// There are three engines. The ESP32-S3 and ESP32-P4 use the files without a suffix.
// MAME_COMPACT: less memory, for chips without PSRAM: 16-bit rows and rings (*_compact.cpp).
// MAME_FIXED: compact, and whole numbers instead of floats, for chips that compute with floats
// in software (*_fixed.cpp). Set MAME_TTS_COMPACT or MAME_TTS_FIXED to try them elsewhere.
#if defined(MAME_TTS_FIXED) || (defined(__riscv) && !defined(__riscv_flen)) || defined(__XTENSA_SOFT_FLOAT__)
#define MAME_FIXED 1
#else
#define MAME_FIXED 0
#endif
#if MAME_FIXED || defined(MAME_TTS_COMPACT) || CONFIG_IDF_TARGET_ESP32
#define MAME_COMPACT 1
#else
#define MAME_COMPACT 0
#endif

// Arduino compiles for size, which costs speed here.
#if defined(ARDUINO) && defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("O2", "no-math-errno")
#endif

#include <stdint.h>

namespace mame {
#if MAME_FIXED
using Real = int32_t;  // rows of the networks in Q16, parameters in Q18, samples in Q24
#else
using Real = float;
#endif
}  // namespace mame
