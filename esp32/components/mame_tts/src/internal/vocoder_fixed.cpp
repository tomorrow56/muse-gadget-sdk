// SPDX-License-Identifier: Apache-2.0
// vocoder_compact.cpp with whole numbers, for chips without a floating-point unit. The transforms
// come from awa-tts-esp32, the sister project. Two things differ from vocoder_compact.cpp: the
// filters are computed once per frame and averaged in between, which gives the same as
// averaging the cepstra, and two steps of the noise share one transform.
#include "optimize.h"
#if MAME_FIXED
#include "vocoder.h"
#include "fastmath.h"
#include "fixed.h"
#include <algorithm>
#include <math.h>

namespace mame {
namespace {
constexpr uint32_t kFits = 120000;  // times a cosine in Q14, this fits in 32 bits

inline int32_t clamp(int32_t x, int32_t lo, int32_t hi) { return x < lo ? lo : x > hi ? hi : x; }
inline int16_t narrow(int32_t x) { return (int16_t)clamp(x, -32767, 32767); }

struct Cx { int32_t r, i; };
/// How large the numbers of a transform are: all of them or-ed together, and their sum.
struct Size {
  uint32_t all = 0, sum = 0;
  void add(int32_t r, int32_t i) { const uint32_t a = (uint32_t)absolute(r), b = (uint32_t)absolute(i); all |= a | b; sum += a + b; }
};

#include "normal.inc"

/// A pass of the transform over groups of 4 H. The distances are constants to save registers.
template <int H> MAME_HOT void pass(Cx *x, const int16_t *c, int s) {
  constexpr int st = 128 / H;
  const int t = 14 + s, u = 1 << (t - 1);
  for (int j = 0; j < H; j++, x++) {
    const int16_t *const c1 = c + j * st, *const c2 = c1 + j * st, *const c3 = c2 + j * st;  // sines; the cosines are 128 further
    const int32_t w1 = c1[128], v1 = c1[0], w2 = c2[128], v2 = c2[0], w3 = c3[128], v3 = c3[0];
    for (Cx *p = x, *const end = x + 256 - j; p < end; p += 4 * H) {
      int32_t r = p[H].r, i = p[H].i;
      const int32_t br = (r * w1 + i * v1 + u) >> t, bi = (i * w1 - r * v1 + u) >> t;
      r = p[3 * H].r; i = p[3 * H].i;
      const int32_t er = (r * w3 + i * v3 + u) >> t, ei = (i * w3 - r * v3 + u) >> t;
      const int32_t qr = br + er, nr = br - er, qi = bi + ei, ni = bi - ei;
      r = p[2 * H].r; i = p[2 * H].i;
      const int32_t dr = (r * w2 + i * v2 + u) >> t, di = (i * w2 - r * v2 + u) >> t;
      r = p->r >> s; i = p->i >> s;
      const int32_t pr = r + dr, mr = r - dr, pi = i + di, mi = i - di;
      p[0].r = pr + qr; p[2 * H].r = pr - qr; p[0].i = pi + qi; p[2 * H].i = pi - qi;
      p[H].r = mr + ni; p[3 * H].r = mr - ni; p[H].i = mi - nr; p[3 * H].i = mi + nr;
    }
  }
}

/// Forward transform of 256 points in place, divided by 2^(what it returns). No result has a
/// magnitude above kFits. Numbers of up to 28 bits, whose sum fits in 32.
MAME_HOT int fft(Cx *x, const int16_t *c, const Size &size) {
  // No number can grow beyond the sum of all, nor by more than 4 in a pass.
  uint32_t most = size.all + (size.all >> 1); int total = 0;
  auto room = [&] { most = most * 4 < size.sum >> total ? most * 4 : size.sum >> total; int s = 0; while (most > kFits) { most >>= 1; s++; } total += s; return s; };
  for (int i = 1; i < 255; i++) {
    const int j = (i & 3) << 6 | (i & 12) << 2 | (i >> 2 & 12) | i >> 6;
    if (j > i) { const Cx t = x[i]; x[i] = x[j]; x[j] = t; }
  }
  const int s = room();
  for (Cx *p = x; p < x + 256; p += 4) {
    const Cx a = p[0], b = p[1], d = p[2], e = p[3];
    const int32_t pr = a.r + d.r, pi = a.i + d.i, mr = a.r - d.r, mi = a.i - d.i, qr = b.r + e.r, qi = b.i + e.i, nr = b.r - e.r, ni = b.i - e.i;
    p[0] = {(pr + qr) >> s, (pi + qi) >> s}; p[1] = {(mr + ni) >> s, (mi - nr) >> s}; p[2] = {(pr - qr) >> s, (pi - qi) >> s}; p[3] = {(mr - ni) >> s, (mi + nr) >> s};
  }
  pass<4>(x, c, room()); pass<16>(x, c, room()); pass<64>(x, c, room());
  return total;
}

/// z: 256 values of a transform of 512 real numbers taken in pairs -> its 257 bins, halved.
MAME_HOT void split(Cx *z, const int16_t *c) {
  const int16_t *co = c + 128;
  z[256] = z[0];
  for (int k = 0; k <= 128; k++) {
    const Cx a = {z[k].r >> 1, z[k].i >> 1}, b = {z[256 - k].r >> 1, z[256 - k].i >> 1};
    const int32_t er = a.r + b.r, ei = a.i - b.i, dr = a.r - b.r, di = a.i + b.i, u = co[k], v = c[k];
    const int32_t wr = (di * u - dr * v) >> 14, wi = -((dr * u + di * v) >> 14);
    z[k] = {(er + wr) >> 1, (ei + wi) >> 1}; z[256 - k] = {(er - wr) >> 1, (wi - ei) >> 1};
  }
}
/// And back (times 2, conjugated), after a shift to the right that leaves 15 bits.
MAME_HOT Size join(Cx *z, const int16_t *c, int shift) {
  const int16_t *co = c + 128; Size size;
  for (int k = 0; k <= 128; k++) {
    const Cx a = {z[k].r >> shift, z[k].i >> shift}, b = {z[256 - k].r >> shift, z[256 - k].i >> shift};
    const int32_t er = a.r + b.r, ei = a.i - b.i, dr = a.r - b.r, di = a.i + b.i, u = co[k], v = c[k];
    const int32_t wr = -((di * u + dr * v) >> 14), wi = (dr * u - di * v) >> 14;
    const Cx f = {er + wr, -(ei + wi)}, g = {er - wr, ei - wi};
    z[k] = f; z[256 - k] = g; size.add(f.r, f.i); size.add(g.r, g.i);
  }
  return size;
}
/// How far to shift a number to the right so that it has so many bits.
inline int excess(uint32_t x, int bits) { const int n = bits_of(x) - bits; return n > 0 ? n : 0; }

constexpr uint32_t kTurns = 667544;  // 2^32 / (2 pi 2^10): turns of an angle in Q10
/// Half a cosine wave, .5 - .5 cos, in Q15.
inline int32_t hann(int32_t co) { return 16384 - co; }

constexpr int32_t kSilent = 86000;  // the largest x for the shift of a Polar
/// e^(-x / 2^12) times the direction of an angle in Q11, both in 15 bits, and a shift that is left to do.
struct Polar {
  int32_t r, i; int shift;
  Polar(int32_t x, int32_t angle, const int16_t *t) {
    const uint32_t p = (uint32_t)x * 11819;  // 2^25 / (ln 2 * 2^12): the power of two in Q25
    const int32_t a = power((int32_t)(p >> 10 & 32767)); shift = (int)(p >> 25);
    const Angle w((uint32_t)angle * (kTurns / 2));
    r = a * w.cosine(t) >> 15; i = a * w.sine(t) >> 15;
  }
};
}  // namespace

bool Vocoder::init() {
  if (!work_.empty() && !rough_.empty()) return true;
  if (!work_.exact(1) || !rough_.exact(kRows * kBins)) return false;
  Work &w = work_[0];
  for (int i = 0; i < 512; i++) w.cos[i] = (int16_t)to_fixed(cos_turns((uint32_t)(i - 128) << 23), 14);
  for (int i = 0; i < 80; i++) lift_h_[i] = to_fixed(i ? 1.0f / (1 + i / 4.0f) : 1, 30);
  for (int i = 0; i < 16; i++) lift_a_[i] = to_fixed(1.0f / (1 + (i + 1) / 4.0f), 30);
  // The weights .5 - .5 cos(2 pi i / 7), made to have squares that add up to 1, in Q12
  static constexpr int16_t kMix[5] = {479, 1556, 2419, 2419, 1556};
  for (int i = 0; i < 5; i++) mix_[i] = kMix[i];
  return true;
}

void Vocoder::reset(float rough, uint32_t seed, FixedNoise fixed) {
  Work &w = work_[0];
  memset(w.v, 0, sizeof w.v); memset(w.acc_h, 0, sizeof w.acc_h); memset(w.acc_z, 0, sizeof w.acc_z); memset(w.pulse, 0, sizeof w.pulse); memset(w.noise, 0, sizeof w.noise); memset(w.over, 0, sizeof w.over);
  fixed_ = fixed; seed_ = seed ? seed : 1;
  frames_ = h_ = z_ = rows_ = 0; phase_ = 0; turns_ = rough > 0;
  for (int i = 0; i < kBins; i++) ramp_[i] = to_fixed(std::min(1.0f, std::max(0.0f, ((float)i * kRate / 512 - 500) / 1500)) * rough, 12);
  voiced_at_[0] = voiced_at_[1] = noisy_at_ = -1;
}

inline int16_t Vocoder::random() {
  seed_ ^= seed_ << 13; seed_ ^= seed_ >> 17; seed_ ^= seed_ << 5;
  const int16_t v = kNormal[seed_ >> 8 & 511];
  return seed_ >> 31 ? (int16_t)-v : v;
}

void Vocoder::add(const int32_t *v) {
  int32_t *o = work_[0].v + (frames_ & 3) * kParams;
  for (int i = 0; i < kParams; i++) o[i] = within(v[i], 1 << 23);  // only a damaged file goes beyond this
  frames_++;
}

/// One frame of pulses and noise.
MAME_HOT void Vocoder::excite(int t, bool last) {
  auto log_f0 = [&](int i) { const float f = 5.29831737f + (float)frame(i)[0] * (1 / 262144.0f); return f < 3.91202301f ? 3.91202301f : f > 7.00306546f ? 7.00306546f : f; };
  const float a = log_f0(t), b = last ? a : log_f0(t + 1), slope = (b - a) / kHop;
  int16_t *o = work_[0].pulse + (t * kHop & (kRing - 1)), *z = work_[0].noise + (t * kHop & (kRing - 1));
  constexpr float kTop = .47f * kRate;
  const float hz = fast_exp(a);
  // The step of the phase, the number of partials in Q20, and the loudness in Q31.
  int32_t f = (int32_t)(hz * (4294967296.0f / kRate)), inv = to_fixed(kTop / hz, 20), root = to_fixed(sqrtf(hz * (2 / kTop)), 31);
  // What a step changes, in Q36: at most 1.3 %. e^x - 1 = x + x^2 / 2 is good to 3e-7.
  const float square = slope * slope * .5f;
  const int32_t up = to_fixed(slope + square, 36), down = to_fixed(square - slope, 36), up_half = to_fixed(slope * .5f + square * .25f, 36);
  uint32_t c = phase_;
  for (int i = 0; i < kHop; i++) {
    c += (uint32_t)f;
    const uint32_t n = (uint32_t)inv >> 20; const int32_t part = inv >> 6 & 16383;
    // The sum of the partials in Q8: sin((n + 1/2) angle) / (2 sin(angle / 2)) - 1/2.
    int32_t sum = (int32_t)n << 8;
    const int32_t under = sine((uint32_t)((int32_t)c >> 1));
    if (absolute(under) > 1024) {  // both are small near 0: bring the upper one to 30 bits
      const int32_t over = sine(n * c + (c >> 1) + (c & 0x80000000u)); int k = 30 - bits_of((uint32_t)absolute(over)); k = clamp(k, 0, 7);
      sum = over * (1 << k) / (under >> (7 - k)) - 128;
    }
    sum += part * (Angle((n + 1) * c).cosine(work_[0].cos) >> 4) >> 16;
    o[i] = narrow((sum * (root >> 16) + 4096) >> 13);
    f += mulh(f, up) >> 4; inv += mulh(inv, down) >> 4; root += mulh(root, up_half) >> 4;
  }
  phase_ = c;
  if (fixed_.noise) for (int i = 0; i < kHop; i++) z[i] = narrow(to_fixed(fixed_.noise[(size_t)t * kHop + i], 13));
  else for (int i = 0; i < kHop; i++) z[i] = random();
}

const int16_t *Vocoder::phase_row(int j) {
  for (; rows_ <= j; rows_++) { int16_t *r = rough_.data() + (rows_ & (kRows - 1)) * kBins; for (int i = 0; i < kBins; i++) r[i] = fixed_.phase ? narrow(to_fixed(fixed_.phase[(size_t)rows_ * kBins + i], 13)) : random(); }
  return rough_.data() + (j & (kRows - 1)) * kBins;
}

/// The filter of the voice of a frame without its loudness: the transform of the cepstrum gives
/// the logarithm of the amplitude (kept in Q11) and the phase (Q10) at once.
MAME_HOT const Vocoder::Pair *Vocoder::voiced_filter(int t) {
  Work &w = work_[0]; Pair *o = w.voiced[t & 1];
  if (voiced_at_[t & 1] == t) return o;
  voiced_at_[t & 1] = t;
  const int32_t *v = frame(t); Cx *z = (Cx *)w.work; int32_t *x = w.work; Size size;
  memset(x, 0, 512 * sizeof *x);
  for (int i = 0; i < 80; i++) x[i] = mulh(v[1 + i], lift_h_[i]) * 4 * (i ? 4 : 8);  // Q20
  for (int i = 0; i < 16; i++) x[511 - i] = mulh(v[81 + i], lift_a_[i]) * 16;
  for (int i = 0; i < 40; i++) size.add(z[i].r, z[i].i);
  for (int i = 248; i < 256; i++) size.add(z[i].r, z[i].i);
  const int s = fft(z, w.cos, size) + 1; split(z, w.cos);
  // Q20 / 2^s -> Q11 and Q10
  auto unit = [](int32_t y, int by) { return by >= 0 ? (y + (1 << by >> 1)) >> by : y * (1 << -by); };
  for (int k = 0; k <= 256; k++) o[k] = {narrow(unit(z[k].r, 9 - s)), narrow(unit(z[k].i, 10 - s))};
  return o;
}

/// The filter of the noise of a frame, without its loudness, and the factor that undoes its scale.
MAME_HOT void Vocoder::noisy_filter(int t) {
  if (noisy_at_ == t) return;
  noisy_at_ = t;
  Work &w = work_[0]; const int32_t *v = frame(t) + 99; Cx *z = (Cx *)w.work; Size size;
  memset(z, 0, 256 * sizeof *z);
  for (int i = 0; i < 32; i++) { const int32_t x = mulh(v[i], lift_h_[i]) * 4 * (i ? 4 : 8); z[i].r = x; size.add(x, 0); }  // both lifters are the same function
  const int s = fft(z, w.cos, size);
  auto unit = [](int32_t y, int by) { return by >= 0 ? (y + (1 << by >> 1)) >> by : y * (1 << -by); };
  int32_t top = -(1 << 30); for (int k = 0; k <= 128; k++) { z[k] = {unit(z[k].r, 8 - s), unit(z[k].i, 9 - s)}; if (z[k].r > top) top = z[k].r; }
  noisy_top_ = top;  // Q12
  for (int k = 0; k <= 128; k++) { const Polar q(std::min(top - z[k].r, kSilent), z[k].i, w.cos); w.noisy[k] = {(int16_t)(q.r >> q.shift), (int16_t)(q.i >> q.shift)}; }
}

/// Steps j and j + 1, where j is even. Both use the same frame.
MAME_HOT void Vocoder::noise_steps(bool end) {
  const int j = z_, stop = end ? frames_ * kHop : 1 << 30, first = end ? std::min(j, 4 * frames_ - 1) : j, second = end ? std::min(j + 1, 4 * frames_ - 1) : j + 1;
  z_ += 2;
  noisy_filter(first >> 2);
  Work &w = work_[0]; Cx *z = (Cx *)w.work; const int16_t *co = w.cos + 128; const int at = j * 64 - 128;
  auto source = [&](int p) -> int32_t { return p >= 0 && p < stop ? w.noise[p & (kRing - 1)] : 0; };
  Size size;
  for (int i = 0; i < 256; i++) { const int32_t h = hann(co[2 * (i <= 128 ? i : 256 - i)]); z[i] = {source(at + i) * h >> 12, source(at + 64 + i) * h >> 12}; size.add(z[i].r, z[i].i); }  // Q13 -> Q16
  int shift = fft(z, w.cos, size); size = Size();
  for (int k = 0; k < 256; k++) {
    const Pair h = w.noisy[k <= 128 ? k : 256 - k]; const int32_t r = h.r, i = k <= 128 ? h.i : -h.i;
    const Cx y = z[k];
    const int32_t a = (y.r * r - y.i * i) >> 10, b = -((y.r * i + y.i * r) >> 10);
    z[k] = {a, b}; size.add(a, b);
  }
  shift += fft(z, w.cos, size);
  // The amplitude never passes e^6. Out in Q24.
  const int32_t *v = frame(first >> 2) + 131;
  auto loud = [&](int s) { const float l = (float)(noisy_top_ + (v[s & 3] >> 6)) * (1 / 4096.0f); Factor f(fast_exp(l > 6 ? 6 : l < -14 ? -14 : l) * ldexpf(1 / (256 * 1.5f), 24 - 16 - 14 + 10 + shift + 1), 15); if (f.shift < 4) f.shift = 4; return f; };
  const Factor f1 = loud(first), f2 = loud(second);
  int32_t *acc = w.acc_z;  // the 256 samples from at on, without what is new; then 64 more
  for (int i = 0; i < 256; i++) { const int32_t h = hann(co[2 * (i <= 128 ? i : 256 - i)]) >> 1; acc[i] += f1.of(z[i].r * h >> 15); acc[64 + i] -= f2.of(z[i].i * h >> 15); }
  // Squared windows add up to 1.5, except in the first block that is written.
  if (j == 2) for (int i = 0; i < 64; i++) { const float h = (float)hann(co[128 - 2 * i]) * (1 / 32768.0f); acc[i] = (int32_t)((float)acc[i] * (1.5f / (1.5f - h * h))); }
  if (at >= 0 && at < stop) for (int i = 0; i < 128; i++) w.over[(at + i) & (kRing - 1)] = narrow((acc[i] + 1024) >> 11);
  memmove(acc, acc + 128, 192 * sizeof *acc); memset(acc + 192, 0, 128 * sizeof *acc);
}

MAME_HOT void Vocoder::voiced_step(bool end, int32_t *out) {
  const int j = h_++, s = end ? std::min(j, 2 * frames_ - 1) : j, at = j * 128 - 256, stop = end ? frames_ * kHop : 1 << 30, next = end ? std::min((s + 1) >> 1, frames_ - 1) : (s + 1) >> 1;
  const Pair *const u = voiced_filter(s >> 1), *const v = voiced_filter(next); const int32_t loud = frame(s >> 1)[97 + (s & 1)] >> 6;  // Q12
  Work &w = work_[0]; Cx *z = (Cx *)w.work; int32_t *x = w.work; const int16_t *co = w.cos + 128;
  Size size;
  for (int i = 0; i < 512; i++) { const int k = at + i; x[i] = k >= 0 && k < stop ? w.pulse[k & (kRing - 1)] * hann(co[i <= 256 ? i : 512 - i]) >> 12 : 0; }  // Q10 -> Q13
  for (int i = 0; i < 256; i++) size.add(z[i].r, z[i].i);
  int shift = fft(z, w.cos, size); split(z, w.cos);
  // Everything relative to the loudest frequency, then as many bits as fit.
  int32_t top = -(1 << 30); for (int k = 0; k <= 256; k++) top = std::max(top, (int32_t)u[k].r + v[k].r);
  top = std::min(top + loud, (int32_t)6 * 4096);
  const int16_t *r[5] = {};
  if (turns_) for (int k = 0; k < 5; k++) r[k] = phase_row(j + k);
  auto turn = [&](int k) { return ((r[0][k] * mix_[0] + r[1][k] * mix_[1] + r[2][k] * mix_[2] + r[3][k] * mix_[3] + r[4][k] * mix_[4]) >> 12) * ramp_[k] >> 14; };  // Q11
  uint32_t all = 0;
  for (int k = 0; k <= 256; k++) {
    const Polar h(clamp(top - loud - u[k].r - v[k].r, 0, kSilent), u[k].i + v[k].i + (ramp_[k] ? turn(k) : 0), w.cos);
    const Cx y = z[k];
    const int32_t r = (y.r * h.r - y.i * h.i) >> h.shift, i = (y.r * h.i + y.i * h.r) >> h.shift;
    z[k] = {r, i}; all |= (uint32_t)(absolute(r) | absolute(i));
  }
  z[0].i = z[256].i = 0;
  const int e = excess(all, 15);
  size = join(z, w.cos, e); shift += e + fft(z, w.cos, size);
  // Out in Q24: 13 and 14 + 1 bits from above, 1 of split(), 15 - 1 of the window.
  Factor scale(fast_exp((float)std::max(top, (int32_t)-14 * 4096) * (1 / 4096.0f)) * ldexpf(1 / (512 * 1.5f), 24 - 13 - 14 + 1 + shift + 1), 15);
  if (scale.shift < 4) scale.shift = 4;  // 8 times full scale: only a damaged file
  auto wave = [&](int i) { const int32_t y = scale.of(x[i] * (hann(co[i <= 256 ? i : 512 - i]) >> 1) >> 15); return i & 1 ? -y : y; };
  int32_t *acc = w.acc_h;
  for (int i = 0; i < 128; i++) out[i] = acc[i] + wave(i);
  for (int i = 128; i < 384; i++) acc[i - 128] = acc[i] + wave(i);
  for (int i = 384; i < 512; i++) acc[i - 128] = wave(i);
  if (j == 2) for (int i = 0; i < 128; i++) { const float h = (float)hann(co[128 - i]) * (1 / 32768.0f); out[i] = (int32_t)((float)out[i] * (1.5f / (1.5f - h * h))); }
}

void Vocoder::add_noise(int j, int32_t *out) const {
  const int at = j * 128 - 256;
  if (at >= 0) { const int16_t *n = work_[0].over + (at & (kRing - 1)); for (int i = 0; i < 128; i++) out[i] += n[i] * 2048; }
}
}  // namespace mame
#endif
