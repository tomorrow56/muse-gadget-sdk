// SPDX-License-Identifier: Apache-2.0
// kernels_compact.cpp and cnn_compact.cpp with whole numbers, for chips without a floating-point unit.
//
// Two weights lie in one 32-bit word, 16 bits apart, so that one multiplication serves two
// columns. The two sums stay apart as long as they fit in 16 bits: the activations are cut
// to about 10 bits, and after some 10 of them the sums move to 32 bits each. Activations
// that are 0, about half of them after the ReLU, are left out.
#include "optimize.h"
#if MAME_FIXED
#include "cnn.h"
#include "fixed.h"
#include <algorithm>
#include <math.h>

namespace mame {
namespace {
constexpr int kReach = 3;    // the kernel is 7 wide
constexpr int kOnce = 6;     // activations multiplied in one go
constexpr int kShare = 2;    // or this many of the largest
constexpr int kStride = 64;  // bytes from one row of a tile to the next
constexpr int kRow = 2048;   // steps of a stored row, whose values have a mean square of 1 and so never pass 16

int widest(const CnnSpec &s) { int m = 1; for (int t = 0; t < s.layers(); t++) m = std::max(m, s.dilation(t)); return m; }

/// A float16 as m * 2^(e - 25).
struct Half {
  int32_t m; int e;
  Half(const uint8_t *p, size_t i) { p += 2 * i; const int x = p[0] | p[1] << 8, f = x & 1023; e = x >> 10 & 31; m = e ? f | 1024 : f; if (!e) e = 1; if (x >> 15) m = -m; }
};
int largest(const uint8_t *p, int n) { int e = 0; for (int i = 0; i < n; i++) e = std::max(e, p[2 * i + 1] >> 2 & 31); return e; }
/// x * 2^left, which fits in 30 bits.
inline int32_t scaled(int64_t x, int left) { return !x ? 0 : left >= 0 ? (int32_t)(x * (1LL << std::min(left, 40))) : left < -50 ? 0 : (int32_t)((x + (1LL << (-left - 1))) >> -left); }

/// Keeps GCC from calculating an address for each access instead of using offsets.
#if defined(__riscv)
#define MAME_POINTER(p) __asm__("" : "+r"(p))
#define MAME_UNROLL _Pragma("GCC unroll 4")
#else
#define MAME_POINTER(p) (void)0
#define MAME_UNROLL
#endif

/// Columns [c, c + cols) of w, at most 32. Of each eight columns, 0 shares a word with 4, 1 with 5, ...
template <int B> MAME_HOT void unpack(const Packed &w, int c, int cols, uint32_t *tile) {
  constexpr uint32_t mask = (1u << B) - 1, pairs = mask | mask << 16, low = (1u << 4 * B) - 1;
  const uint32_t row_bits = (uint32_t)w.cols * B;
  const int bits = cols * B;
  uint32_t bit = (uint32_t)c * B;
  for (int r = w.rows; r; r--, bit += row_bits, tile += kStride / 4) {
    uint32_t *o = tile; MAME_POINTER(o);
    const uint8_t *q = w.q + (bit >> 3);
#if defined(__riscv)
    // Flash is read in whole words. Never one that holds no bit of this tile.
    int s = (int)((uintptr_t)q & 3) * 8 + (bit & 7), left = bits;
    const uint32_t *p = (const uint32_t *)((uintptr_t)q & ~(uintptr_t)3); MAME_POINTER(p);
    uint32_t word = *p++;
    for (;;) {
      uint32_t x = word >> s;
      s += 8 * B;
      if (s >= 32) { s -= 32; if (left > 8 * B - s) { word = *p++; x |= s ? word << (8 * B - s) : 0; } }
#else
    for (int left = bits, s = bit & 7;; q += B) {
      uint64_t all = 0; for (int i = 0; i * 8 < s + (left < 8 * B ? left : 8 * B); i++) all |= (uint64_t)q[i] << 8 * i;
      const uint32_t x = (uint32_t)(all >> s);
#endif
      const uint32_t y = (x & low) | (x >> 4 * B) << 16;
      o[0] = y & pairs; o[1] = y >> B & pairs; o[2] = y >> 2 * B & pairs; o[3] = y >> 3 * B & pairs;
      o += 4; left -= 8 * B;
      if (left <= 0) break;
    }
  }
}

/// Adds kOnce rows of the tile times activations to P sums. first: the sums start at 0.
/// last: they move on to low (all of the word) and high (the upper half).
template <int P, bool first, bool last> MAME_HOT void add(const Term *t, const uint8_t *tile, uint32_t *sum, uint32_t *low, int32_t *high) {
  const uint32_t *p0 = (const uint32_t *)(tile + t[0].at), *p1 = (const uint32_t *)(tile + t[1].at), *p2 = (const uint32_t *)(tile + t[2].at), *p3 = (const uint32_t *)(tile + t[3].at), *p4 = (const uint32_t *)(tile + t[4].at), *p5 = (const uint32_t *)(tile + t[5].at);
  const uint32_t a0 = (uint32_t)(int32_t)t[0].a, a1 = (uint32_t)(int32_t)t[1].a, a2 = (uint32_t)(int32_t)t[2].a, a3 = (uint32_t)(int32_t)t[3].a, a4 = (uint32_t)(int32_t)t[4].a, a5 = (uint32_t)(int32_t)t[5].a;
  MAME_POINTER(p0); MAME_POINTER(p1); MAME_POINTER(p2); MAME_POINTER(p3); MAME_POINTER(p4); MAME_POINTER(p5); MAME_POINTER(sum); MAME_POINTER(low); MAME_POINTER(high);
#if defined(__riscv)
#pragma GCC unroll 16
#endif
  for (int j = 0; j < P; j++) {
    uint32_t s = p0[j] * a0 + p1[j] * a1 + p2[j] * a2 + p3[j] * a3 + p4[j] * a4 + p5[j] * a5;
    if (!first) s += sum[j];
    if (last) { low[j] += s; high[j] += (int32_t)(s + 0x8000) >> 16; } else sum[j] = s;
  }
}
template <int P> MAME_HOT void runs(const TermRow &r, const uint8_t *tile, uint32_t *low, int32_t *high) {
  uint32_t sum[P];
  const Term *t = r.terms;
  for (const uint8_t *n = r.runs; int k = *n; n++) {
    if (k == 1) { add<P, true, true>(t, tile, sum, low, high); t += kOnce; continue; }
    add<P, true, false>(t, tile, sum, low, high); t += kOnce;
    for (k -= 2; k; k--, t += kOnce) add<P, false, false>(t, tile, sum, low, high);
    add<P, false, true>(t, tile, sum, low, high); t += kOnce;
  }
}

/// emit(row, first column, columns, sums) gets the sums of a[k] * (2 code[k] - top), up to 32 at once.
template <class Emit> MAME_HOT void multiply(Scratch &s, int n, const Packed &w, Emit &&emit) {
  uint32_t *const tile = s.tile.data(); const int top = (1 << w.bits) - 1;
  for (int c = 0; c < w.cols; c += 32) {
    const int cols = std::min(32, w.cols - c), words = (cols + 7) >> 3 << 2;
    if (w.bits == 3) unpack<3>(w, c, cols, tile); else if (w.bits == 4) unpack<4>(w, c, cols, tile); else unpack<2>(w, c, cols, tile);
    for (int i = 0; i < n; i++) {
      uint32_t low[16] = {0}; int32_t high[16] = {0}, out[32]; const TermRow &r = s.list[i];
      if (words == 16) runs<16>(r, (const uint8_t *)tile, low, high);
      else for (int k = 0; k < words; k += 4) runs<4>(r, (const uint8_t *)(tile + k), low + k, high + k);
      const int32_t mean = r.sum * top;
      for (int k = 0; k < words; k++) { int32_t *o = out + 2 * (k & ~3) + (k & 3); o[0] = (int32_t)(low[k] - ((uint32_t)high[k] << 16)) * 2 - mean; o[4] = high[k] * 2 - mean; }
      emit(i, c, cols, (const int32_t *)out);
    }
  }
}

/// Q31 of a factor per column, relative to 2^(e - 14).
MAME_HOT void factors(const uint8_t *p, int c, int cols, int e, int32_t *out) { for (int j = 0; j < cols; j++) { const Half h(p, c + j); const int down = e - h.e; out[j] = h.m * (1 << 20) >> std::min(down, 31); } }

/// All magnitudes or-ed together, which has as many bits as the largest one.
MAME_HOT uint32_t or_all(const int32_t *x, int n) {
  uint32_t all = 0; const int32_t *const end = x + n;
  for (; x + 4 <= end; x += 4) { const int32_t a = x[0], b = x[1], c = x[2], d = x[3]; all |= (uint32_t)((a ^ a >> 31) | (b ^ b >> 31) | (c ^ c >> 31) | (d ^ d >> 31)); }
  for (; x < end; x++) all |= (uint32_t)absolute(*x);
  return all;
}

/// Writes row / its magnitude * unit, and returns that magnitude in the unit of the row.
template <class T> MAME_HOT int32_t scale(const int32_t *x, T *out, int d, float unit) {
  // The squares of 14 bits each, so that 256 of them fit.
  const int by = std::max(1, bits_of(or_all(x, d)) - 14);
  uint32_t s = 0;
  MAME_UNROLL for (int i = 0; i < d; i++) { const int32_t v = ((x[i] >> (by - 1)) + 1) >> 1; s += (uint32_t)(v * v) >> 4; }
  const float r = sqrtf(ldexpf((float)s, 2 * by + 4) / (float)d + 515);  // 1.2e-7 in Q32; next to nothing in rows with fewer bits
  const int32_t k = to_fixed(unit / r, 28);
  MAME_UNROLL for (int i = 0; i < d; i++) out[i] = (T)((mulh((int32_t)((uint32_t)x[i] * 32), k) + 1) >> 1);
  return r < 2147483520.0f ? (int32_t)r : 2147483520;
}

/// Gains, offsets and unpacked depthwise weights for layer t. What a layer gives is in steps of 2^(result - 30) / (2 kRow).
int enter(const CnnSpec &spec, Scratch &s, int t) {
  const int d = spec.d; const Packed &dw = spec.dw[t % spec.blocks];
  int32_t *g = s.affine.data(), *b = g + d; int8_t *w = s.dw.data();
  auto size = [](const Half &a, const Half &c) { return bits_of((uint32_t)absolute(a.m * c.m)) + a.e + c.e - 50; };
  int e = -100;
  // u < 2^22 times the gain, plus the sum of the weights * kRow < 2^18 times the offset, must stay below 2^30.
  for (int j = 0; j < d; j++) { const Half f(dw.scale, j); e = std::max(e, std::max(size(f, Half(spec.g, (size_t)t * d + j)) + 23, size(f, Half(spec.b, (size_t)t * d + j)) + 19)); }
  for (int j = 0, i = 0; j < d; j++) {
    const Half f(dw.scale, j), gain(spec.g, (size_t)t * d + j), offset(spec.b, (size_t)t * d + j);
    g[j] = scaled(gain.m * f.m, gain.e + f.e - 50 + 53 - e); b[j] = scaled((int64_t)(offset.m * f.m) * kRow, offset.e + f.e - 50 + 30 - e);
    for (int k = 0; k < 7; k++, i++) w[i] = (int8_t)(2 * (dw.q[i >> 1] >> (i & 1) * 4 & 15) - 15);
  }
  return e;
}

/// Adds what layer t computes for rows [from, from + m) to out. norm starts at row base; rows outside [0, end) are 0.
MAME_HOT void apply(const CnnSpec &spec, Scratch &s, int t, int unit, int base, int end, int from, int m, int32_t *out) {
  const int d = spec.d, x = spec.hidden, dl = spec.dilation(t), block = t % spec.blocks;
  const Packed &w1 = spec.w1[block], &w2 = spec.w2[block];
  const int16_t *norm = s.norm.data(); const int8_t *w = s.dw.data(); const int32_t *g = s.affine.data(), *b = g + d;
  int32_t *line = s.wide.data();
  int shift[32], first = 0; int32_t f[32];
  for (int i = 0; i < m; i++) {
    const int16_t *r[7];
    int lo = 7, hi = 0;
    for (int k = 0; k < 7; k++) {
      const int at = from + i + (k - kReach) * dl;
      if (at >= 0 && at < end) { r[k] = norm + (size_t)(at - base) * d; lo = std::min(lo, k); hi = k + 1; }
    }
    if (lo == 0 && hi == 7) {
      const int16_t *r0 = r[0], *r1 = r[1], *r2 = r[2], *r3 = r[3], *r4 = r[4], *r5 = r[5], *r6 = r[6]; const int8_t *v = w;
      MAME_UNROLL for (int j = 0; j < d; j++, v += 7) {
        const int32_t v0 = v[0], v1 = v[1], v2 = v[2], v3 = v[3], v4 = v[4], v5 = v[5], v6 = v[6];
        const int32_t u = r0[j] * v0 + r1[j] * v1 + r2[j] * v2 + r3[j] * v3 + r4[j] * v4 + r5[j] * v5 + r6[j] * v6;
        line[j] = mulh(u * 512, g[j]) + (v0 + v1 + v2 + v3 + v4 + v5 + v6) * b[j];
      }
    } else {
      for (int j = 0; j < d; j++) { int32_t u = 0, ones = 0; for (int k = lo; k < hi; k++) { const int32_t v = w[j * 7 + k]; u += r[k][j] * v; ones += v; } line[j] = mulh(u * 512, g[j]) + ones * b[j]; }
    }
    shift[i] = s.pick(i, line, d, w1.bits);
  }
  const int e1 = largest(w1.scale, w1.cols), e2 = largest(w2.scale, w2.cols);
  int32_t *wide = s.wide.data();
  first = -1;
  multiply(s, m, w1, [&](int i, int c, int cols, const int32_t *y) {
    if (c != first) { factors(w1.scale, c, cols, e1, f); first = c; }
    int32_t *o = wide + (size_t)i * x + c;
    MAME_UNROLL for (int j = 0; j < cols; j++) o[j] = y[j] > 0 ? mulh(y[j] * 1024, f[j]) : 0;
  });
  for (int i = 0; i < m; i++) shift[i] += s.pick(i, wide + (size_t)i * x, x, w2.bits);
  // Halves of 3 scales, 2^11 steps in a row, twice 9 bits from mulh(), to the unit of the rows.
  const int down = 3 + 11 + 18 - spec.fraction + 30 - unit - (e1 - 14) - (e2 - 14);
  first = -1;
  multiply(s, m, w2, [&](int i, int c, int cols, const int32_t *y) {
    if (c != first) { factors(w2.scale, c, cols, e2, f); first = c; }
    int32_t *o = out + (size_t)i * d + c; const int k = down - shift[i];
    if (k > 0) { const int by = std::min(k, 31), half = 1 << (by - 1); MAME_UNROLL for (int j = 0; j < cols; j++) o[j] += (mulh(y[j] * 1024, f[j]) + half) >> by; }
    else for (int j = 0; j < cols; j++) o[j] = (int32_t)((uint32_t)o[j] + ((uint32_t)mulh(y[j] * 1024, f[j]) << std::min(-k, 31)));  // only a damaged file
  });
}
}  // namespace

float half(const uint8_t *p) {
  const uint32_t x = p[0] | p[1] << 8, e = x >> 10 & 31, f = x & 1023, s = x >> 15 << 31;
  union { uint32_t u; float f; } v;
  if (!e) { v.f = (float)f * (1.0f / 16777216.0f); v.u |= s; return v.f; }
  v.u = s | (e + 112) << 23 | f << 13;
  return v.f;
}

void normalize(const float *x, float *out, int d) {
  float s = 0; for (int j = 0; j < d; j++) s += x[j] * x[j];
  s = 1.0f / sqrtf(s / (float)d + 1.2e-7f);
  for (int j = 0; j < d; j++) out[j] = x[j] * s;
}
void normalize(const int32_t *x, int32_t *out, int d) { scale(x, out, d, 65536); }

const char *kernel_name() { return "whole numbers, two weights per word"; }

MAME_HOT int Scratch::pick(int row, const int32_t *x, int n, int bits) {
  // The products of a group must fit in 16 bits. With kShare large activations it is full; most
  // groups get kOnce small ones, so that the activations can keep more bits.
  const int top = (1 << bits) - 1; const int32_t budget = 32767 / top, most = budget / kShare;
  TermRow &r = list[row]; Term *const terms_ = terms.data() + (size_t)row * width; uint8_t *const marks_ = marks.data() + (size_t)row * (width / kOnce + 1);
  r.terms = terms_; r.runs = marks_;
  const uint32_t all = or_all(x, n);
  int e = std::max(0, bits_of(all) - 12);  // at most 3 too few
  if (all >> e > (uint32_t)most) { uint32_t m = 0; for (int i = 0; i < n; i++) { const uint32_t a = (uint32_t)absolute(x[i]); if (a > m) m = a; } while ((m >> e) + 1 > (uint32_t)most) e++; }
  for (;; e++) {
    const int32_t half = 1 << e >> 1; int32_t sum = 0, used = 0, six = 0;
    Term *o = terms_, *stop = o + kOnce; uint8_t *run = marks_;
    *run = 0;
    auto close = [&] { while (o != stop) *o++ = {0, 0}; if (used + six > budget) { *++run = 0; used = 0; } used += six; ++*run; six = 0; stop += kOnce; };
    uint32_t at = 0; const int32_t *p = x, *const end = x + n;
    MAME_UNROLL for (; p < end; p++, at += kStride) {
      const int32_t a = (*p + half) >> e;
      if (!a) continue;
      const int32_t size = absolute(a);
      if (six + size > budget) { close(); if (stop > terms_ + width) break; }
      const Term t = {(uint16_t)at, (int16_t)a}; *o++ = t; sum += a; six += size;
      if (o == stop) { close(); if (stop > terms_ + width) { p++; break; } }
    }
    // Full before the end: too many small groups. Smaller numbers make larger ones.
    while (p < end && !((*p + half) >> e)) p++;
    if (p < end) continue;
    if (six) close();
    if (*run) *++run = 0;
    r.sum = sum;
    return e;
  }
}

bool Scratch::fit(const CnnSpec &s, int chunk) {
  auto room = [](auto &v, size_t n) { return v.size() >= n || (v.free(), v.exact(n)); };
  const int most = std::max(s.hidden, s.d) + kOnce; width = std::max(width, (most + kOnce - 1) / kOnce * kOnce);
  return chunk <= 32 && s.hidden <= kMaxInner && s.hidden >= s.d && room(norm, (size_t)(2 * kReach * widest(s) + chunk) * s.d) && room(size, (size_t)(2 * kReach * widest(s) + chunk)) &&
         room(wide, (size_t)chunk * s.hidden) && room(terms, (size_t)chunk * width) && room(marks, (size_t)chunk * (width / kOnce + 1)) && room(tile, (size_t)std::max(s.hidden, s.d) * (kStride / 4)) &&
         room(dw, (size_t)7 * s.d) && room(affine, (size_t)2 * s.d);
}

void Scratch::product(const Real *x, const Packed &w, float *out) {
  const int e = pick(0, x, w.rows, w.bits); const float unit = ldexpf(.5f, e - 16);
  multiply(*this, 1, w, [&](int, int c, int cols, const int32_t *y) { for (int j = 0; j < cols; j++) out[c + j] = (float)y[j] * half_at(w.scale, c + j) * unit; });
}

MAME_HOT void Scratch::product(const Real *x, int n, const Packed &w, const int32_t *by, const int32_t *plus, Real *out) {
  int e[32]; for (int i = 0; i < n; i++) e[i] = pick(i, x + (size_t)i * w.rows, w.rows, w.bits);
  multiply(*this, n, w, [&](int i, int c, int cols, const int32_t *y) { int32_t *o = out + (size_t)i * w.cols + c; for (int j = 0; j < cols; j++) o[j] = mulh((int32_t)((uint32_t)y[j] << (e[i] + 3)), by[c + j]) + plus[c + j]; });
}

bool CnnStream::init(const CnnSpec &spec, int chunk, int limit) {
  spec_ = spec; chunk_ = chunk;
  if (!layers_.exact(spec.layers())) return false;
  int at = 0;
  for (int t = 0; t < spec.layers(); t++) { const int dl = spec.dilation(t); layers_[t] = {dl, at, 0, 0, 0}; at += std::min(2 * kReach * dl, limit); }
  if (!hist_.exact((size_t)at * spec.d) || !scale_.exact(at)) return false;
  reset();
  return true;
}

void CnnStream::reset() {
  flushed_ = 0;
  for (Layer &l : layers_) l.have = l.end = l.done = 0;
}

MAME_HOT int CnnStream::step(Scratch &s, int t, const int32_t *h, int n, bool flush, int32_t *out) {
  Layer &l = layers_[t];
  const int d = spec_.d, reach = kReach * l.dilation, base = l.end - l.have;
  int16_t *const hist = hist_.data() + (size_t)l.at * d, *const norm = s.norm.data(); int32_t *const kept = scale_.data() + l.at, *const size = s.size.data();
  // The rows this layer looks at, with a mean square of 1, and their magnitudes.
  memcpy(norm, hist, (size_t)l.have * d * sizeof *norm); memcpy(size, kept, l.have * sizeof *size);
  for (int i = 0; i < n; i++) size[l.have + i] = scale(h + (size_t)i * d, norm + (size_t)(l.have + i) * d, d, kRow);
  l.end += n;
  const int from = l.done, to = flush ? std::min(l.end, from + chunk_) : std::max(from, l.end - reach), m = to - from;
  l.done = to;
  const int keep = std::max(0, to - reach); l.have = l.end - keep;
  memcpy(hist, norm + (size_t)(keep - base) * d, (size_t)l.have * d * sizeof *hist); memcpy(kept, size + keep - base, l.have * sizeof *kept);
  if (m > 0) {
    for (int i = 0; i < m; i++) { const int16_t *x = norm + (size_t)(from - base + i) * d; int32_t *o = out + (size_t)i * d; const int32_t by = size[from - base + i]; MAME_UNROLL for (int j = 0; j < d; j++) o[j] = mulh(x[j] * 65536, by) * 32; }
    apply(spec_, s, t, enter(spec_, s, t), base, l.end, from, m, out);
  }
  return m;
}

int CnnStream::forward(Scratch &s, int from, int n, int32_t *out) {
  for (int t = from; t < (int)layers_.size() && n; t++) n = step(s, t, out, n, false, out);
  for (int i = 0; i < n; i++) normalize(out + (size_t)i * spec_.d, out + (size_t)i * spec_.d, spec_.d);
  return n;
}

int CnnStream::push(Scratch &s, const int32_t *h, int n, int32_t *out) { return forward(s, 1, step(s, 0, h, n, false, out), out); }

int CnnStream::finish(Scratch &s, int32_t *out) {
  while (flushed_ < (int)layers_.size()) {
    Layer &l = layers_[flushed_];
    if (l.done == l.end) { flushed_++; continue; }
    const int n = forward(s, flushed_ + 1, step(s, flushed_, nullptr, 0, true, out), out);
    if (n) return n;
  }
  return 0;
}
}  // namespace mame
#endif
