// SPDX-License-Identifier: Apache-2.0
// Matrix kernels. The packed weights never leave flash: eight columns at a time
// are unpacked to int16 in internal RAM, multiplied, and forgotten.
//
// A stored code q stands for (q - (2^bits - 1) / 2) * scale = (2q - (2^bits - 1)) * scale / 2,
// so the integer weight 2q - (2^bits - 1) is exact. Only the activations are
// rounded, to int16 with one scale per row.
#pragma once
#include "optimize.h"
#include "cores.h"
#include "port.h"

namespace mame {

/// Bit-packed tensor [rows, cols] in the model file, low bits first.
struct Packed {
  const uint8_t *q = nullptr;      // codes
  const uint8_t *scale = nullptr;  // float16, one per column (by_column) or per row
  uint16_t rows = 0, cols = 0;
  uint8_t bits = 4;
};

float half(const uint8_t *p);  // little-endian float16, any alignment
inline float half_at(const uint8_t *p, size_t i) { return half(p + 2 * i); }

/// The code that starts at this bit; the bits above it are not cleared.
inline int code_at(const uint8_t *q, size_t bit, int bits) {
  const int shift = bit & 7, v = q[bit >> 3] >> shift;
  return shift + bits > 8 ? v | q[(bit >> 3) + 1] << (8 - shift) : v;
}

constexpr int kMaxInner = 352;                  // longest shared dimension of a product
constexpr int kLanes = 8;
/// Rows of activations are this far apart, so that the vector instructions can read
/// whole groups of eight: the widths of the voices, 76 and 116, are not multiples of 8.
constexpr int padded(int n) { return (n + kLanes - 1) & ~(kLanes - 1); }

#if defined(ESP_PLATFORM) && !defined(MAME_TTS_NO_SIMD) && (CONFIG_IDF_TARGET_ESP32 || CONFIG_IDF_TARGET_ESP32S3 || CONFIG_IDF_TARGET_ESP32P4)
#define MAME_SIMD 1
#endif
/// Weights in a tile: w[k][8], or w[8][k] for the ESP32, which multiplies one column after the
/// other and wants the activations kShift places after an aligned address.
#if MAME_SIMD && CONFIG_IDF_TARGET_ESP32
#define MAME_COLUMNS 1
#else
#define MAME_COLUMNS 0
#endif
constexpr int kShift = MAME_COLUMNS;

#if MAME_FIXED
void normalize(const float *x, float *out, int d);
void normalize(const int32_t *x, int32_t *out, int d);  // Q16
const char *kernel_name();
#else
/// Internal RAM for one tile of unpacked weights.
struct alignas(16) Tile { int16_t w[kLanes]; };
/// One for each core.
struct Weights { Tile *tile[MAME_CORES]; Cores &cores; };

/// x[0..n) = q * scale. Returns the scale.
float quantize(const float *x, int16_t *q, int n);

/// out[n][cols] = a[n][rows] * w * a_scale, with padded(rows) values from one row of a to
/// the next. add=true adds to out. With relu=true, negative results become 0.
/// stride: floats per row of out.
void multiply(const int16_t *a, const float *a_scale, int n, const Packed &w, const Weights &room,
              float *out, int stride, bool add, bool relu);

/// One row by eight unpacked columns. k is a multiple of 8, a and w 16-byte aligned (a + kShift).
void dot8_c(const int16_t *a, const int16_t *w, int k, int32_t *out);
/// The kernel in use: the same results as dot8_c().
void dot8(const int16_t *a, const int16_t *w, int k, int32_t *out);
const char *kernel_name();

/// Row-wise x / sqrt(mean(x^2) + 1.2e-7) * g + b. g and b are float16 rows, or null.
void normalize(const float *x, float *out, int d, const float *g, const float *b);
#endif
}  // namespace mame
