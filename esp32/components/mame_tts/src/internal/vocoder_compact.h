// SPDX-License-Identifier: Apache-2.0
// Source-filter vocoder: a band-limited pulse train and white noise, each shaped
// by a cepstral filter. The method comes from chibi-tts and tiny-voca by way of
// mame-tts (see NOTICE). vocoder.h for chips with little memory: 16-bit rings.
#pragma once
#include "optimize.h"
#include "cores.h"
#include "port.h"

namespace mame {

constexpr int kRate = 24000, kHop = 256, kParams = 135, kBlock = 128;

/// Fixed random numbers for tests. Null: use the generator.
struct FixedNoise { const float *noise = nullptr, *phase = nullptr; };

class Vocoder {
 public:
#if MAME_FIXED
  explicit Vocoder(Heap &h) : work_(h, Mem::Fast), rough_(h, Mem::Fast) {}
  void release() { work_.free(); rough_.free(); }
#else
  explicit Vocoder(Heap &h) : fast_(h, Mem::Fast), rough_(h, Mem::Fast) {}
  void release() { fast_.free(); rough_.free(); }
#endif
  bool init();
  /// rough: strength of the phase noise, 0 or 1.2
  void reset(float rough, uint32_t seed, FixedNoise fixed = {});
  /// Takes one frame of kParams values. sink(const Real *, int) gets kBlock samples at a time.
  template <class Sink> void push(const Real *v, Sink &&sink) { add(v); run(false, sink); }
  template <class Sink> void finish(Sink &&sink) { if (frames_) { run(true, sink); } }
  Cores *cores = nullptr;  // for the engine with floats

 private:
  void add(const Real *v);
  void excite(int t, bool last);
#if MAME_FIXED
  void noise_steps(bool end);
#else
  void noise_step(bool end);
#endif
  void voiced_step(bool end, Real *out);
  template <class Sink> void run(bool end, Sink &&sink) {
    if (end) excite(frames_ - 1, true); else if (frames_ > 1) excite(frames_ - 2, false);
    const int ready = end ? 0 : (frames_ - 1) * kHop;
#if MAME_FIXED
    Real *const block_ = work_[0].block;
    while (end ? z_ < 4 * frames_ + 2 : z_ * 64 + 192 <= ready) noise_steps(end);
#else
    auto all_noise = [&] { while (end ? z_ < 4 * frames_ + 2 : z_ * 64 + 128 <= ready) noise_step(end); };
#if MAME_CORES > 1
    if (cores && !end) {  // one core for the noise, one for the pulses
      const int first = h_; std::atomic<bool> taken{false};
      cores->share([&](int who) {
        if (!who) while (h_ < first + kBlocks && h_ * 128 + 256 <= ready) voiced_step(false, block_ + (h_ - first) * kBlock);
        if (!taken.exchange(true)) all_noise();
      });
      for (int j = first; j < h_; j++) { float *const x = block_ + (j - first) * kBlock; add_noise(j, x); if (j >= 2) sink((const Real *)x, kBlock); }
    }
#endif
    all_noise();
#endif
    while (end ? h_ < 2 * frames_ + 2 : h_ * 128 + 256 <= ready) {
      const bool emits = h_ >= 2;
      voiced_step(end, block_); add_noise(h_ - 1, block_);
      if (emits) sink((const Real *)block_, kBlock);
    }
  }
  void add_noise(int j, Real *out) const;
  int16_t random();
  const int16_t *phase_row(int j);
  static constexpr int kBins = 257, kRows = 8, kBlocks = MAME_CORES;  // blocks computed at once
#if MAME_FIXED
  struct Pair { int16_t r, i; };
  static constexpr int kRing = 1024;
  struct Work {
    int32_t v[4 * kParams];                      // the last four frames
    int32_t acc_h[384], acc_z[320];              // overlaps
    int32_t work[2 * 257], block[kBlock];
    int16_t pulse[kRing], noise[kRing], over[kRing];  // rings
    int16_t cos[512];                            // of (i - 128) / 512 turns, in Q14
    Pair voiced[2][257], noisy[129];             // log amplitude and phase of two frames; the filter of the noise
  };
  const int32_t *frame(int t) const { return work_[0].v + (t & 3) * kParams; }
  const Pair *voiced_filter(int t);
  void noisy_filter(int t);
  Vec<Work> work_;
  int32_t lift_h_[80], lift_a_[16], noisy_top_ = 0;
  int voiced_at_[2], noisy_at_ = -1;
#else
  const float *frame(int t) const { return v_ + (t & 3) * kParams; }

  Vec<float> fast_;
  float *v_ = nullptr;                                          // the last four frames
  int16_t *pulse_ = nullptr, *noise_ = nullptr, *over_ = nullptr;  // rings
  float *acc_h_ = nullptr, *acc_z_ = nullptr, *work_ = nullptr, *noise_work_ = nullptr, *twiddle_ = nullptr, *block_ = nullptr;
  uint16_t rev_[256];
  float lift_h_[80], lift_a_[16], lift_n_[32];
#endif
  Vec<int16_t> rough_;  // the last rows of phase noise, in 1 / 8192
  Real ramp_[kBins], mix_[5];
  bool turns_ = false;
  int frames_ = 0, h_ = 0, z_ = 0, rows_ = 0;
  uint32_t phase_ = 0, seed_ = 1;
  FixedNoise fixed_;
};
}  // namespace mame
