// SPDX-License-Identifier: Apache-2.0
#include "optimize.h"
#if MAME_COMPACT && !MAME_FIXED
#include "cnn.h"
#include <algorithm>

namespace mame {
namespace {
constexpr int kReach = 3;  // the kernel is 7 wide

int widest(const CnnSpec &s) { int m = 1; for (int t = 0; t < s.layers(); t++) m = std::max(m, s.dilation(t)); return m; }

/// Gains, offsets and unpacked depthwise weights for layer t.
void enter(const CnnSpec &spec, Scratch &s, int t) {
  const int d = spec.d;
  float *g = s.affine.data(), *b = g + d, *w = s.dw.data();
  for (int j = 0; j < d; j++) { g[j] = half_at(spec.g, (size_t)t * d + j); b[j] = half_at(spec.b, (size_t)t * d + j); }
  const Packed &dw = spec.dw[t % spec.blocks];  // [channel][tap], one scale per channel
  for (int j = 0, i = 0; j < d; j++) {
    const float half_scale = half_at(dw.scale, j) * 0.5f;
    for (int k = 0; k < 7; k++, i++) w[i] = (float)(2 * (dw.q[i >> 1] >> (i & 1) * 4 & 15) - 15) * half_scale;
  }
}

/// Adds what layer t computes for rows [from, from + m) to out. norm starts at row base; rows outside [0, end) are 0.
MAME_HOT void apply(const CnnSpec &spec, Scratch &s, int t, int base, int end, int from, int m, float *out) {
  const int d = spec.d, x = spec.hidden, dl = spec.dilation(t), block = t % spec.blocks;
  const float *norm = s.norm.data(), *w = s.dw.data();
  float *line = s.wide.data();
  int16_t *q = s.codes();
  for (int i = 0; i < m; i++) {
    const float *r[7];
    int lo = 7, hi = 0;
    for (int k = 0; k < 7; k++) {
      const int at = from + i + (k - kReach) * dl;
      if (at >= 0 && at < end) { r[k] = norm + (size_t)(at - base) * d; lo = std::min(lo, k); hi = k + 1; }
    }
    if (lo == 0 && hi == 7) {
      const float *r0 = r[0], *r1 = r[1], *r2 = r[2], *r3 = r[3], *r4 = r[4], *r5 = r[5], *r6 = r[6], *v = w;
      for (int j = 0; j < d; j += 2, v += 14) {  // two at a time: the FPU needs a few cycles per result
        float a = r0[j] * v[0], b = r0[j + 1] * v[7];
        a += r1[j] * v[1]; b += r1[j + 1] * v[8]; a += r2[j] * v[2]; b += r2[j + 1] * v[9]; a += r3[j] * v[3]; b += r3[j + 1] * v[10];
        a += r4[j] * v[4]; b += r4[j + 1] * v[11]; a += r5[j] * v[5]; b += r5[j + 1] * v[12]; a += r6[j] * v[6]; b += r6[j + 1] * v[13];
        line[j] = a; line[j + 1] = b;
      }
    } else {
      for (int j = 0; j < d; j++) { float y = 0; for (int k = lo; k < hi; k++) y += r[k][j] * w[j * 7 + k]; line[j] = y; }
    }
    s.scale[i] = quantize(line, q + (size_t)i * padded(d), d);
  }
  multiply(q, s.scale, m, spec.w1[block], s.weights(), s.wide.data(), x, false, true);
  for (int i = 0; i < m; i++) s.scale[i] = quantize(s.wide.data() + (size_t)i * x, q + (size_t)i * x, x);
  multiply(q, s.scale, m, spec.w2[block], s.weights(), out, d, true, false);
}
}  // namespace

bool Scratch::fit(const CnnSpec &s, int chunk) {
  auto room = [](auto &v, size_t n) { return v.size() >= n || (v.free(), v.exact(n)); };
  return chunk <= 32 && s.hidden <= kMaxInner && s.hidden >= padded(s.d) && room(norm, (size_t)(2 * kReach * widest(s) + chunk) * s.d) && room(wide, (size_t)chunk * s.hidden) &&
         room(q, (size_t)chunk * s.hidden + kShift) && room(tile, (size_t)MAME_CORES * s.hidden) && room(dw, (size_t)7 * s.d) && room(affine, (size_t)3 * s.d);
}

bool CnnStream::init(const CnnSpec &spec, int chunk, int limit) {
  spec_ = spec; chunk_ = chunk;
  if (!layers_.exact(spec.layers())) return false;
  int at = 0;
  for (int t = 0; t < spec.layers(); t++) { const int dl = spec.dilation(t); layers_[t] = {dl, at, 0, 0, 0}; at += std::min(2 * kReach * dl, limit); }
  if (!hist_.exact((size_t)at * spec.d)) return false;
  if (!scale_.exact(at)) return false;
  reset();
  return true;
}

void CnnStream::reset() {
  flushed_ = 0;
  for (Layer &l : layers_) l.have = l.end = l.done = 0;
}

int CnnStream::step(Scratch &s, int t, const float *h, int n, bool flush, float *out) {
  Layer &l = layers_[t];
  const int d = spec_.d, reach = kReach * l.dilation, base = l.end - l.have;
  Kept *hist = hist_.data() + (size_t)l.at * d;
  float *norm = s.norm.data(), *mid = s.wide.data();
  l.end += n;
  const int from = l.done, to = flush ? std::min(l.end, from + chunk_) : std::max(from, l.end - reach), m = to - from;
  if (m > 0) {
    enter(spec_, s, t);
    const float *g = s.affine.data(), *b = g + d; float *line = s.affine.data() + 2 * d;
    for (int i = base; i < l.end; i++) {
      const float *row = line;
      if (i - base < l.have) {
        const Kept *kept = hist + (size_t)(i - base) * d;
        const float k = scale_[l.at + i - base];
        for (int j = 0; j < d; j++) line[j] = (float)kept[j] * k;
      }
      else row = h + (size_t)(i - base - l.have) * d;
      normalize(row, norm + (size_t)(i - base) * d, d, g, b);
      if (i >= from && i < to) memcpy(mid + (size_t)(i - from) * d, row, d * sizeof(float));
    }
  }
  l.done = to;
  // What later rows need stays. New rows are kept in 16 bits.
  const int keep = std::max(0, to - reach), drop = keep - base, old = std::max(0, l.have - drop);
  if (old && drop) memmove(hist, hist + (size_t)drop * d, (size_t)old * d * sizeof *hist);
  float *scale = scale_.data() + l.at;
  if (old && drop) memmove(scale, scale + drop, old * sizeof *scale);
  for (int i = std::max(keep, l.end - n), at = old; i < l.end; i++, at++) scale[at] = quantize(h + (size_t)(i - l.end + n) * d, hist + (size_t)at * d, d);
  l.have = l.end - keep;
  if (m > 0) {
    memcpy(out, mid, (size_t)m * d * sizeof(float));
    apply(spec_, s, t, base, l.end, from, m, out);
  }
  return m;
}

int CnnStream::forward(Scratch &s, int from, int n, float *out) {
  for (int t = from; t < (int)layers_.size() && n; t++) n = step(s, t, out, n, false, out);
  for (int i = 0; i < n; i++) normalize(out + (size_t)i * spec_.d, out + (size_t)i * spec_.d, spec_.d, nullptr, nullptr);
  return n;
}

int CnnStream::push(Scratch &s, const float *h, int n, float *out) {
  return forward(s, 1, step(s, 0, h, n, false, out), out);
}

int CnnStream::finish(Scratch &s, float *out) {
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
