// SPDX-License-Identifier: Apache-2.0
#include "optimize.h"
#if MAME_COMPACT && !MAME_FIXED
#include "vocoder.h"
#include "fastmath.h"
#include <algorithm>
#include <math.h>

namespace mame {
namespace {
constexpr int kRing = 1024, kTwiddles = 384;
constexpr int kWindow = 512;  // behind the twiddles
constexpr float kPulse = 1024, kNoise = 8192;  // steps of the 16-bit rings per unit

MAME_HOT inline int16_t narrow(float x) { return x >= 32767 ? 32767 : x <= -32767 ? -32767 : (int16_t)(x + (x < 0 ? -0.5f : 0.5f)); }

#include "normal.inc"

struct Cx { float r, i; };

/// Forward FFT of n = 2^k points in place. w holds exp(-2 pi i j / 512).
MAME_HOT void fft(Cx *x, int n, const Cx *w, const uint16_t *rev, int rev_n) {
  const int skip = rev_n / n;  // bit reversal of n points from the table for rev_n
  int shift = 0; while (1 << shift < skip) shift++;
  for (int i = 0; i < n; i++) { const int j = rev[i] >> shift; if (j > i) std::swap(x[i], x[j]); }
  int h = 1, log = 0; while (1 << log < n) log++;
  if (log & 1) { for (int i = 0; i < n; i += 2) { const Cx a = x[i], b = x[i + 1]; x[i] = {a.r + b.r, a.i + b.i}; x[i + 1] = {a.r - b.r, a.i - b.i}; } h = 2; }
  for (; h < n; h *= 4) {
    const int st = 512 / (4 * h);
    for (int i = 0; i < n; i += 4 * h) {
      Cx *p0 = x + i, *p1 = p0 + h, *p2 = p1 + h, *p3 = p2 + h;
      {
        const Cx a = *p0, t1 = *p1, t2 = *p2, t3 = *p3;
        const float ar = a.r + t1.r, ai = a.i + t1.i, br = a.r - t1.r, bi = a.i - t1.i, cr = t2.r + t3.r, ci = t2.i + t3.i, dr = t2.r - t3.r, di = t2.i - t3.i;
        *p0++ = {ar + cr, ai + ci}; *p2++ = {ar - cr, ai - ci}; *p1++ = {br + di, bi - dr}; *p3++ = {br - di, bi + dr};
      }
      const Cx *w2 = w + st, *w1 = w + 2 * st, *w3 = w + 3 * st;
      for (int j = 1; j < h; j++, w2 += st, w1 += 2 * st, w3 += 3 * st) {
        const Cx a = *p0, b = *p1, c = *p2, d = *p3;
        const float t1r = b.r * w1->r - b.i * w1->i, t1i = b.r * w1->i + b.i * w1->r;
        const float t2r = c.r * w2->r - c.i * w2->i, t2i = c.r * w2->i + c.i * w2->r;
        const float t3r = d.r * w3->r - d.i * w3->i, t3i = d.r * w3->i + d.i * w3->r;
        const float ar = a.r + t1r, ai = a.i + t1i, br = a.r - t1r, bi = a.i - t1i, cr = t2r + t3r, ci = t2i + t3i, dr = t2r - t3r, di = t2i - t3i;
        *p0++ = {ar + cr, ai + ci}; *p2++ = {ar - cr, ai - ci}; *p1++ = {br + di, bi - dr}; *p3++ = {br - di, bi + dr};
      }
    }
  }
}
}  // namespace

bool Vocoder::init() {
  if (!fast_.empty()) return true;
  const size_t sizes[] = {4 * kParams, 512, 256, 3 * kRing / 2, 1024, 512 * (MAME_CORES - 1), 2 * kTwiddles + kWindow, kBlocks * kBlock};
  float *rings;
  float **parts[] = {&v_, &acc_h_, &acc_z_, &rings, &work_, &noise_work_, &twiddle_, &block_};
  size_t total = 0; for (size_t n : sizes) total += (n + 3) & ~3u;
  if (!fast_.exact(total) || !rough_.exact(kRows * kBins)) return false;
  float *p = fast_.data();
  for (size_t i = 0; i < sizeof sizes / sizeof *sizes; i++) { *parts[i] = p; p += (sizes[i] + 3) & ~3u; }
  if (MAME_CORES == 1) noise_work_ = work_;
  pulse_ = (int16_t *)(void *)rings; noise_ = pulse_ + kRing; over_ = noise_ + kRing;
  for (int i = 0; i < kTwiddles; i++) { twiddle_[2 * i] = cosf(kTurn * 4294967296.0f * i / 512); twiddle_[2 * i + 1] = -sinf(kTurn * 4294967296.0f * i / 512); }
  for (int i = 0; i < kWindow; i++) twiddle_[2 * kTwiddles + i] = .5f - .5f * twiddle_[2 * (i > 256 ? 512 - i : i)];
  for (int i = 0; i < 256; i++) { int r = 0; for (int b = 0; b < 8; b++) r |= (i >> b & 1) << (7 - b); rev_[i] = (uint16_t)r; }
  for (int i = 0; i < 80; i++) lift_h_[i] = i ? 1.0f / (1 + i / 4.0f) : 2.0f;
  for (int i = 0; i < 16; i++) lift_a_[i] = 1.0f / (1 + (i + 1) / 4.0f);
  for (int i = 0; i < 32; i++) lift_n_[i] = i ? 1.0f / (1 + i / 4.0f) : 2.0f;
  float n = 0;
  for (int i = 0; i < 5; i++) { mix_[i] = .5f - .5f * cosf(kTurn * 4294967296.0f * (i + 1) / 7); n += mix_[i] * mix_[i]; }
  for (float &x : mix_) x /= sqrtf(n) * kNoise;
  return true;
}

void Vocoder::reset(float rough, uint32_t seed, FixedNoise fixed) {
  memset(fast_.data(), 0, (size_t)(work_ - fast_.data()) * sizeof(float));  // rings and overlaps
  fixed_ = fixed; seed_ = seed ? seed : 1;
  frames_ = h_ = z_ = rows_ = 0; phase_ = 0; turns_ = rough > 0;
  for (int i = 0; i < kBins; i++) ramp_[i] = std::min(1.0f, std::max(0.0f, (i * (float)kRate / 512 - 500) / 1500)) * rough;
}

inline int16_t Vocoder::random() {
  seed_ ^= seed_ << 13; seed_ ^= seed_ >> 17; seed_ ^= seed_ << 5;
  const int16_t v = kNormal[seed_ >> 8 & 511];
  return seed_ >> 31 ? (int16_t)-v : v;
}

void Vocoder::add(const float *v) { memcpy(v_ + (frames_ & 3) * kParams, v, kParams * sizeof(float)); frames_++; }

/// One frame of pulses and noise.
MAME_HOT void Vocoder::excite(int t, bool last) {
  auto log_f0 = [&](int i) { return logf(std::min(1100.0f, std::max(50.0f, 200.0f * expf(frame(i)[0])))); };
  const float a = log_f0(t), b = last ? a : log_f0(t + 1), step = (b - a) / kHop;
  // f, 1 / f and sqrt(f) follow the same exponential.
  float f = expf(a), inv = 1.0f / f, root = sqrtf(f * (2.0f / (.47f * kRate)));
  const float up = expm1f(step), down = expm1f(-step), up_half = expm1f(step / 2), to_phase = 4294967296.0f / kRate;
  int16_t *o = pulse_ + (t * kHop & (kRing - 1)), *z = noise_ + (t * kHop & (kRing - 1));
  uint32_t c = phase_;
  for (int i = 0; i < kHop; i++) {
    c += (uint32_t)(f * to_phase + 0.5f);
    const float h = (.47f * kRate) * inv;
    const uint32_t n = (uint32_t)h;
    const float d = 2.0f * sin_poly((float)(int32_t)c * (kTurn * 0.5f) * 0.5f);  // sin of a quarter of the angle ...
    const float e = cos_poly((float)(int32_t)c * (kTurn * 0.5f) * 0.5f), s = d * e * 2.0f;  // ... doubled: 2 sin(th / 2)
    const float sum = fabsf(s) < 1e-6f ? (float)n : sin_turns(n * c + (c >> 1) + (c & 0x80000000u)) / s - .5f;
    o[i] = narrow((sum + (h - (float)n) * cos_turns((n + 1) * c)) * root * kPulse);
    f += f * up; inv += inv * down; root += root * up_half;
  }
  phase_ = c;
  if (fixed_.noise) for (int i = 0; i < kHop; i++) z[i] = narrow(fixed_.noise[(size_t)t * kHop + i] * kNoise);
  else for (int i = 0; i < kHop; i++) z[i] = random();
}

const int16_t *Vocoder::phase_row(int j) {
  for (; rows_ <= j; rows_++) { int16_t *r = rough_.data() + (rows_ & (kRows - 1)) * kBins; for (int i = 0; i < kBins; i++) r[i] = fixed_.phase ? narrow(fixed_.phase[(size_t)rows_ * kBins + i] * kNoise) : random(); }
  return rough_.data() + (j & (kRows - 1)) * kBins;
}

namespace {
/// The Hann window of 512 / st points.
MAME_HOT inline float hann(const Cx *w, int st, int i) { return ((const float *)(w + kTwiddles))[i * st]; }

/// z = cepstrum + i * windowed source -> filtered source times the window, added to acc.
/// phase: extra phase per bin, or null.
MAME_HOT void shape(Cx *z, int n, const float *phase, const Cx *w, const uint16_t *rev, float *acc) {
  const int half = n / 2, st = 512 / n;
  // n = 512 is one step past the reversal table: split it into two transforms of 256.
  if (n == 512) {
    Cx *e = z, *o = z + 256;
    static_assert(sizeof(Cx) == 8, "");
    // Decimation in frequency: sums hold the even bins, differences the odd bins.
    for (int i = 0; i < 256; i++) {
      const Cx a = e[i], b = o[i]; const float dr = a.r - b.r, di = a.i - b.i;
      e[i] = {a.r + b.r, a.i + b.i}; o[i] = {dr * w[i].r - di * w[i].i, dr * w[i].i + di * w[i].r};
    }
    fft(e, 256, w, rev, 256); fft(o, 256, w, rev, 256);
  } else fft(z, n, w, rev, 256);
  auto bin = [&](int k) -> const Cx & { return n == 512 ? z[(k & 1) << 8 | k >> 1] : z[k]; };
  Cx y[257];
  for (int k = 0; k <= half; k++) {
    const Cx p = bin(k), q = bin((n - k) & (n - 1));
    const float ar = .5f * (p.r + q.r), ai = .5f * (p.i - q.i), xr = .5f * (p.i + q.i), xi = .5f * (q.r - p.r);
    const float g = fast_exp(std::min(6.0f, std::max(-14.0f, ar)));
    float s, c;
    sincos_fast(ai + (phase ? phase[k] : 0), s, c);
    y[k] = {g * (xr * c - xi * s), g * (xr * s + xi * c)};
  }
  y[0].i = y[half].i = 0;
  // Real inverse transform of n points as a complex one of n / 2 points.
  for (int k = 0; k < half; k++) {
    const Cx a = y[k], b = {y[half - k].r, -y[half - k].i};
    const float er = a.r + b.r, ei = a.i + b.i, dr = a.r - b.r, di = a.i - b.i, wr = w[k * st].r, wi = -w[k * st].i;
    const float od_r = dr * wr - di * wi, od_i = dr * wi + di * wr;
    z[k] = {er - od_i, -(ei + od_r)};
  }
  fft(z, half, w, rev, 256);
  const float scale = 1.0f / (float)n;
  // Both halves of the window have the same values.
  for (int k = 0; k < half; k++) { acc[2 * k] += z[k].r * scale * hann(w, st, 2 * k); acc[2 * k + 1] -= z[k].i * scale * hann(w, st, 2 * k + 1); }
}

/// The first hop of the overlap is settled. Squared windows add up to 1.5, except in
/// the first block that is written, where the window before the start is missing.
MAME_HOT void settle(float *acc, int n, int hop, const Cx *w, bool first, float *out) {
  if (first) for (int i = 0; i < hop; i++) { const float v = hann(w, 512 / n, i + n - hop); out[i] = acc[i] / (1.5f - v * v); }
  else for (int i = 0; i < hop; i++) out[i] = acc[i] * (1.0f / 1.5f);
  memmove(acc, acc + hop, (n - hop) * sizeof(float));
  memset(acc + n - hop, 0, hop * sizeof(float));
}
}  // namespace

MAME_HOT void Vocoder::noise_step(bool end) {
  const int j = z_++, s = end ? std::min(j, 4 * frames_ - 1) : j, at = j * 64 - 128, stop = end ? frames_ * kHop : 1 << 30;
  const float *v = frame(s >> 2);
  Cx *z = (Cx *)noise_work_; const Cx *w = (const Cx *)twiddle_;
  for (int i = 0; i < 256; i++) { const int p = at + i; z[i] = {0, p >= 0 && p < stop ? (float)noise_[p & (kRing - 1)] * (1 / kNoise) * hann(w, 2, i) : 0}; }
  for (int i = 0; i < 32; i++) z[i].r = v[99 + i] * lift_n_[i];
  z[0].r += v[131 + (s & 3)];
  shape(z, 256, nullptr, w, rev_, acc_z_);
  float out[64];
  settle(acc_z_, 256, 64, w, j == 2, out);
  if (at >= 0 && at < stop) for (int i = 0; i < 64; i++) over_[(at & (kRing - 1)) + i] = narrow(out[i] * kNoise);
}

MAME_HOT void Vocoder::voiced_step(bool end, float *out) {
  const int j = h_++, s = end ? std::min(j, 2 * frames_ - 1) : j, at = j * 128 - 256, stop = end ? frames_ * kHop : 1 << 30;
  const float *p = frame(s >> 1), *q = frame(end ? std::min((s + 1) >> 1, frames_ - 1) : (s + 1) >> 1);
  Cx *z = (Cx *)work_; const Cx *w = (const Cx *)twiddle_;
  for (int i = 0; i < 512; i++) { const int k = at + i; z[i] = {0, k >= 0 && k < stop ? (float)pulse_[k & (kRing - 1)] * (1 / kPulse) * hann(w, 1, i) : 0}; }
  for (int i = 0; i < 80; i++) z[i].r = .5f * (p[1 + i] + q[1 + i]) * lift_h_[i];
  for (int i = 0; i < 16; i++) z[511 - i].r = .5f * (p[81 + i] + q[81 + i]) * lift_a_[i];
  z[0].r += p[97 + (s & 1)];
  float turn[kBins];
  if (turns_) {
    const int16_t *r[5];
    for (int k = 0; k < 5; k++) r[k] = phase_row(j + k);
    for (int i = 0; i < kBins; i++) turn[i] = ((float)r[0][i] * mix_[0] + (float)r[1][i] * mix_[1] + (float)r[2][i] * mix_[2] + (float)r[3][i] * mix_[3] + (float)r[4][i] * mix_[4]) * ramp_[i];
  }
  shape(z, 512, turns_ ? turn : nullptr, w, rev_, acc_h_);
  settle(acc_h_, 512, 128, w, j == 2, out);
}

void Vocoder::add_noise(int j, float *out) const {
  const int at = j * 128 - 256;
  if (at >= 0) { const int16_t *n = over_ + (at & (kRing - 1)); for (int i = 0; i < 128; i++) out[i] += (float)n[i] * (1 / kNoise); }
}
}  // namespace mame
#endif
