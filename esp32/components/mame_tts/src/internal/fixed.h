// SPDX-License-Identifier: Apache-2.0
// Arithmetic for chips without a floating-point unit, such as the ESP32-C3. There, one
// operation on floats takes some 100 cycles, the upper half of a 32-bit product 5, and the
// lower half 1. So the inner loops multiply numbers of few bits.
// Comments give the unit of a number as Qn: it counts steps of 2^-n.
#pragma once
#include <stdint.h>

namespace mame {

inline int32_t mulh(int32_t a, int32_t b) { return (int32_t)((int64_t)a * b >> 32); }
inline int32_t absolute(int32_t x) { return x < 0 ? -x : x; }
inline int32_t within(int32_t x, int32_t most) { return x > most ? most : x < -most ? -most : x; }
inline int bits_of(uint32_t x) { return x ? 32 - __builtin_clz(x) : 0; }

/// x * 2^n as a whole number. For numbers that are set a few times per frame or less.
inline int32_t to_fixed(float x, int n) {
  union { float f; int32_t i; } v; v.f = x;
  if (!(v.i & 0x7f800000)) return 0;
  v.i += n * (1 << 23);
  return v.f >= 2147483520.0f ? 2147483520 : v.f <= -2147483520.0f ? -2147483520 : (int32_t)(v.f + (v.f < 0 ? -.5f : .5f));
}

/// Multiplies by a float that is not negative: a whole number, then a shift.
struct Factor {
  int32_t by; int shift;
  /// bits: of the whole number, at most 24.
  Factor(float x, int bits) {
    union { float f; int32_t i; } v; v.f = x;
    shift = bits + 126 - (v.i >> 23); by = ((v.i & 0x7fffff) | 0x800000) >> (24 - bits);
    if (shift > 31) { shift = 31; by = 0; }
  }
  /// x * factor for an x whose product with by fits in 32 bits.
  int32_t of(int32_t x) const { return shift >= 0 ? x * by >> shift : x * by * (1 << -shift); }
};

/// 2^-f in Q15 for f in Q15, 0 <= f < 1. Off by 1e-4 at most.
inline int32_t power(int32_t f) { return 32768 - (f * (22668 - (f * (7595 - (f * 1312 >> 15)) >> 15)) >> 15); }

/// The place of an angle, in 2^-32 turns, in a table of cos(2 pi (i - 128) / 512) in Q14,
/// and what is left, in radians in Q20.
struct Angle {
  uint32_t i; int32_t rest;
  explicit Angle(uint32_t p) : i((p + (1u << 22)) >> 23), rest(((int32_t)(p - (i << 23)) >> 8) * 201 >> 9) {}
  int32_t sine(const int16_t *t) const { return t[i & 511] + (t[(i + 128) & 511] * rest >> 20); }
  int32_t cosine(const int16_t *t) const { return t[(i + 128) & 511] - (t[i & 511] * rest >> 20); }
};

/// Sine in Q30 of p / 2^32 turns, with small relative errors near 0 as well.
inline int32_t sine(uint32_t p) {
  const int32_t u = (p + 0x40000000u) >> 31 ? (int32_t)(0x80000000u - p) : (int32_t)p;  // Q32 of a turn, so Q30 of a quarter
  const int32_t z = mulh(u, u) * 4;
  int32_t y = 170606834 - mulh(z, 9317562) * 4;
  y = 1387056924 - mulh(z, y) * 4;
  y = 1686624950 - mulh(z, y) * 2;
  return mulh(u, y) * 4;
}
}  // namespace mame
