// SPDX-License-Identifier: Apache-2.0
#include "optimize.h"
#if MAME_COMPACT && !MAME_FIXED
#include "kernels.h"
#include <math.h>

namespace mame {

float half(const uint8_t *p) {
  const uint32_t x = p[0] | p[1] << 8, e = x >> 10 & 31, f = x & 1023, s = x >> 15 << 31;
  union { uint32_t u; float f; } v;
  if (!e) { v.f = (float)f * (1.0f / 16777216.0f); v.u |= s; return v.f; }  // subnormal: f * 2^-24
  v.u = s | (e + 112) << 23 | f << 13;  // like upstream, 31 is an ordinary exponent
  return v.f;
}

namespace {
inline int32_t bits_of(float x) { union { float f; int32_t i; } v; v.f = x; return v.i; }
inline float float_of(int32_t x) { union { int32_t i; float f; } v; v.i = x; return v.f; }
/// Rounds to the nearest integer. |x| <= 32767.
inline int32_t nearest(float x) {
#if defined(__XTENSA__)
  int32_t r; __asm__("round.s %0, %1, 0" : "=a"(r) : "f"(x)); return r;
#elif defined(__riscv_flen)
  int32_t r; __asm__("fcvt.w.s %0, %1, rne" : "=r"(r) : "f"(x)); return r;
#else
  return bits_of(x + 12582912.0f) - 0x4b400000;  // 1.5 * 2^23 leaves the integer in the low bits
#endif
}
}  // namespace

MAME_HOT float quantize(const float *x, int16_t *q, int n) {
  // Without the sign, floats compare like integers.
  int32_t m = 0;
  const int32_t *b = (const int32_t *)(const void *)x;
  int i = 0;
  for (; i + 4 <= n; i += 4) {
    const int32_t p0 = b[i] & 0x7fffffff, p1 = b[i + 1] & 0x7fffffff, p2 = b[i + 2] & 0x7fffffff, p3 = b[i + 3] & 0x7fffffff;
    m = p0 > m ? p0 : m; m = p1 > m ? p1 : m; m = p2 > m ? p2 : m; m = p3 > m ? p3 : m;
  }
  for (; i < n; i++) { const int32_t p = b[i] & 0x7fffffff; m = p > m ? p : m; }
  const float top = float_of(m);
  if (!(top > 1e-30f) || m >= 0x7f800000) { memset(q, 0, n * sizeof *q); return 0; }
  const float inv = 32767.0f / top;
  for (i = 0; i + 4 <= n; i += 4) {
    const float y0 = x[i] * inv, y1 = x[i + 1] * inv, y2 = x[i + 2] * inv, y3 = x[i + 3] * inv;
    const int32_t r0 = nearest(y0), r1 = nearest(y1), r2 = nearest(y2), r3 = nearest(y3);
    q[i] = (int16_t)r0; q[i + 1] = (int16_t)r1; q[i + 2] = (int16_t)r2; q[i + 3] = (int16_t)r3;
  }
  for (; i < n; i++) q[i] = (int16_t)nearest(x[i] * inv);
  return top / 32767.0f;
}

MAME_HOT void dot8_c(const int16_t *a, const int16_t *w, int k, int32_t *out) {
  int32_t s[kLanes] = {0};
#if MAME_COLUMNS
  for (int j = 0; j < kLanes; j++) for (int i = 0; i < k; i++) s[j] += (int32_t)a[i] * *w++;
#else
  for (int i = 0; i < k; i++, w += kLanes) {
    const int32_t x = a[i];
    for (int j = 0; j < kLanes; j++) s[j] += x * w[j];
  }
#endif
  for (int j = 0; j < kLanes; j++) out[j] = s[j];
}

#if MAME_COLUMNS
extern "C" void mame_dot8_esp32(const int16_t *a, const int16_t *w, int k, int32_t *out);
void dot8(const int16_t *a, const int16_t *w, int k, int32_t *out) { mame_dot8_esp32(a, w, k, out); }
#elif MAME_SIMD
extern "C" void mame_dot8_p4(const int16_t *a, const int16_t *w, int k, void *lanes);
MAME_HOT void dot8(const int16_t *a, const int16_t *w, int k, int32_t *out) {
  int32_t v[16] __attribute__((aligned(16)));
  mame_dot8_p4(a, w, k, v);
  for (int j = 0; j < kLanes; j++) out[j] = v[2 * j];
}
#else
void dot8(const int16_t *a, const int16_t *w, int k, int32_t *out) { dot8_c(a, w, k, out); }
#endif

namespace {
#if   MAME_SIMD && !MAME_COLUMNS
extern "C" void mame_unpack4_p4(const uint8_t *p, int stride, int groups, int16_t *out);
#define unpack4 mame_unpack4_p4
#endif

/// Two unpacked weights per entry: for a byte (4 bit), six bits (3 bit) or a nibble (2 bit).
struct Tables {
  uint32_t four[256], three[64], two[16];
  static uint32_t pair(int a, int b, int top) { return (uint16_t)(2 * a - top) | (uint32_t)(uint16_t)(2 * b - top) << 16; }
  Tables() {
    for (int i = 0; i < 256; i++) four[i] = pair(i & 15, i >> 4, 15);
    for (int i = 0; i < 64; i++) three[i] = pair(i & 7, i >> 3, 7);
    for (int i = 0; i < 16; i++) two[i] = pair(i & 3, i >> 2, 3);
  }
};
const Tables &tables() { static const Tables t; return t; }

#if MAME_COLUMNS
/// Columns [c, c + 8) of w, one after the other. Columns and rows past the end, up to a multiple of 8, become 0.
/// The codes of two rows are interleaved, so that a look-up gives two weights of the same column.
template <int B> MAME_HOT void unpack(const Packed &w, int c, Tile *tile, const uint32_t *table) {
  constexpr uint32_t code = (1u << B) - 1, each = code | code << 2 * B | code << 4 * B | (uint32_t)((uint64_t)code << 6 * B);
  constexpr int pair = 2 * B;
  const int left = w.cols - c, cols = left < kLanes ? left : kLanes, rows = padded(w.rows), step = rows / 2, codes = cols * B;
  const uint32_t row_bits = (uint32_t)w.cols * B;
  // Flash is read in whole words, and never one without a code of this tile.
  uint32_t bit = (uint32_t)c * B + (uint32_t)((uintptr_t)w.q & 3) * 8;
  const uint32_t *const words = (const uint32_t *)((uintptr_t)w.q & ~(uintptr_t)3);
  auto next = [&]() -> uint32_t {
    const uint32_t *p = words + (bit >> 5); const int s = bit & 31; bit += row_bits;
    uint32_t x = p[0] >> s; if (s + codes > 32) x |= p[1] << (32 - s);
    return x;
  };
  uint32_t *o = (uint32_t *)(void *)tile[0].w;
  int r = 0;
  for (; r + 2 <= w.rows; r += 2, o++) {
    const uint32_t x = next(), y = next(), even = (x & each) | (y & each) << B, odd = (x >> B & each) | (y & each << B);
    constexpr uint32_t m = (1u << pair) - 1;
    uint32_t *q = o, *const u = o + 4 * step;
    q[0] = table[even & m]; q[step] = table[odd & m]; q += 2 * step;
    q[0] = table[even >> pair & m]; q[step] = table[odd >> pair & m];
    u[0] = table[even >> 2 * pair & m]; u[step] = table[odd >> 2 * pair & m]; q = u + 2 * step;
    q[0] = table[even >> 3 * pair & m]; q[step] = table[odd >> 3 * pair & m];
  }
  int16_t *z = tile[0].w;
  if (r < w.rows) { const uint32_t x = next(); for (int j = 0; j < kLanes; j++) z[j * rows + r] = (int16_t)table[x >> j * B & code]; r++; }
  for (int j = 0; j < kLanes; j++, z += rows) for (int i = j < cols ? r : 0; i < rows; i++) z[i] = 0;
}
MAME_HOT void unpack(const Packed &w, int c, Tile *tile, const Tables &t) {
  if (w.bits == 4) unpack<4>(w, c, tile, t.four); else if (w.bits == 3) unpack<3>(w, c, tile, t.three); else unpack<2>(w, c, tile, t.two);
}
#else
/// Columns [c, c + 8) of w. Columns and rows past the end, up to a multiple of 8, become 0.
MAME_HOT void unpack(const Packed &w, int c, Tile *tile, const Tables &t) {
  const int left = w.cols - c, cols = left < kLanes ? left : kLanes;
  const uint32_t row_bits = (uint32_t)w.cols * w.bits, first = (uint32_t)c * w.bits;
  uint32_t *o = (uint32_t *)tile[0].w;
  for (int r = w.rows; r < padded(w.rows); r++) memset(tile[r].w, 0, sizeof tile[r].w);
  if (cols == kLanes && w.bits == 3) {
    // Eight codes are three bytes. In every other row they may start in the middle of a byte.
    uint32_t bit = first;
    for (int r = 0; r < w.rows; r++, bit += row_bits, o += 4) {
      const uint8_t *p = w.q + (bit >> 3); const uint32_t shift = bit & 7;
      uint32_t x = p[0] | p[1] << 8 | (uint32_t)p[2] << 16;
      if (shift) x = (x | (uint32_t)p[3] << 24) >> shift;
      o[0] = t.three[x & 63]; o[1] = t.three[x >> 6 & 63]; o[2] = t.three[x >> 12 & 63]; o[3] = t.three[x >> 18 & 63];
    }
    return;
  }
  if (cols == kLanes && w.bits == 4) {
#if MAME_SIMD
    if (!(w.rows & 3) && !(row_bits & 31)) return unpack4(w.q + (first >> 3), (int)(row_bits >> 3), w.rows >> 2, tile[0].w);
#endif
    uint32_t bit = first;
    for (int r = 0; r < w.rows; r++, bit += row_bits, o += 4) {
      const uint8_t *p = w.q + (bit >> 3);
      if (bit & 7) for (int k = 0; k < 4; k++) o[k] = t.four[p[k] >> 4 | (p[k + 1] & 15) << 4];
      else { o[0] = t.four[p[0]]; o[1] = t.four[p[1]]; o[2] = t.four[p[2]]; o[3] = t.four[p[3]]; }
    }
    return;
  }
  if (cols == kLanes && w.bits == 2 && !(row_bits & 7)) {
    const uint8_t *p = w.q + (first >> 3);
    for (int r = 0; r < w.rows; r++, p += row_bits >> 3, o += 4) { const uint32_t a = p[0], b = p[1]; o[0] = t.two[a & 15]; o[1] = t.two[a >> 4]; o[2] = t.two[b & 15]; o[3] = t.two[b >> 4]; }
    return;
  }
  const int mask = (1 << w.bits) - 1;
  for (int r = 0; r < w.rows; r++) {
    uint32_t bit = r * row_bits + first;
    int16_t *v = tile[r].w;
    for (int j = 0; j < kLanes; j++, bit += w.bits) v[j] = j < cols ? (int16_t)(2 * (code_at(w.q, bit, w.bits) & mask) - mask) : 0;
  }
}
#endif

/// The product for columns [c, c + 8).
MAME_HOT void columns(const int16_t *a, const float *a_scale, int n, const Packed &w, int c, const Tables &t, Tile *tile,
                      float *out, int stride, bool add, bool relu) {
  int32_t acc[kLanes] __attribute__((aligned(16)));
  const int rows = padded(w.rows);
  unpack(w, c, tile, t);
  const int cols = w.cols - c < kLanes ? w.cols - c : kLanes;
  float s[kLanes];
  for (int j = 0; j < cols; j++) s[j] = half_at(w.scale, c + j) * 0.5f;
  for (int i = 0; i < n; i++) {
    dot8(a + i * rows, tile[0].w, rows, acc);
    float *o = out + i * stride + c;
    const float as = a_scale[i];
    if (cols == kLanes && relu) {
      for (int j = 0; j < kLanes; j += 4) {
        // Negative sums become 0 before they are floats.
        const int32_t *p = acc + j; const float *m = s + j; float *y = o + j;
        const float a0 = (float)(p[0] & ~(p[0] >> 31)) * as, a1 = (float)(p[1] & ~(p[1] >> 31)) * as, a2 = (float)(p[2] & ~(p[2] >> 31)) * as, a3 = (float)(p[3] & ~(p[3] >> 31)) * as;
        y[0] = a0 * m[0]; y[1] = a1 * m[1]; y[2] = a2 * m[2]; y[3] = a3 * m[3];
      }
    } else if (cols == kLanes && add) {
      for (int j = 0; j < kLanes; j += 4) {
        const int32_t *p = acc + j; const float *m = s + j; float *y = o + j;
        const float a0 = (float)p[0] * as, a1 = (float)p[1] * as, a2 = (float)p[2] * as, a3 = (float)p[3] * as;
        y[0] += a0 * m[0]; y[1] += a1 * m[1]; y[2] += a2 * m[2]; y[3] += a3 * m[3];
      }
    } else if (relu) for (int j = 0; j < cols; j++) { const float v = (float)acc[j] * (as * s[j]); o[j] = v > 0 ? v : 0; }
    else if (add) for (int j = 0; j < cols; j++) o[j] += (float)acc[j] * (as * s[j]);
    else for (int j = 0; j < cols; j++) o[j] = (float)acc[j] * (as * s[j]);
  }
}
}  // namespace

MAME_HOT void multiply(const int16_t *a, const float *a_scale, int n, const Packed &w, const Weights &room,
                       float *out, int stride, bool add, bool relu) {
  const Tables &t = tables();
  std::atomic<int> next{0};
  auto work = [&](int who) {
    Tile *const tile = room.tile[who];
    for (int c; (c = next.fetch_add(kLanes)) < w.cols;) columns(a, a_scale, n, w, c, t, tile, out, stride, add, relu);
  };
  if (w.cols > kLanes) room.cores.share(work); else work(0);
}

const char *kernel_name() {
#if   MAME_COLUMNS
  return "int16 MAC16 (ESP32)";
#elif MAME_SIMD
  return "int16 PIE (ESP32-P4)";
#else
  return "int16 C";
#endif
}

MAME_HOT void normalize(const float *x, float *out, int d, const float *g, const float *b) {
  float s = 0;
  float s1 = 0, s2 = 0, s3 = 0;  // d is a multiple of 4
  for (int j = 0; j < d; j += 4) { s += x[j] * x[j]; s1 += x[j + 1] * x[j + 1]; s2 += x[j + 2] * x[j + 2]; s3 += x[j + 3] * x[j + 3]; }
  s += s1 + s2 + s3;
  s = 1.0f / sqrtf(s / (float)d + 1.2e-7f);
  if (g) for (int j = 0; j < d; j += 4) {
    const float y0 = x[j] * s, y1 = x[j + 1] * s, y2 = x[j + 2] * s, y3 = x[j + 3] * s;
    out[j] = y0 * g[j] + b[j]; out[j + 1] = y1 * g[j + 1] + b[j + 1]; out[j + 2] = y2 * g[j + 2] + b[j + 2]; out[j + 3] = y3 * g[j + 3] + b[j + 3];
  }
  else for (int j = 0; j < d; j++) out[j] = x[j] * s;
}
}  // namespace mame
#endif
