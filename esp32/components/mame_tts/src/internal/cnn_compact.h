// SPDX-License-Identifier: Apache-2.0
// cnn.h for chips with little memory: rows wait in 16 bits, and nothing is computed as a whole.
#pragma once
#include "kernels.h"
#include "optimize.h"

namespace mame {

struct CnnSpec {
  int d = 0, hidden = 0, blocks = 0, loops = 0;
  int fraction = 16;                  // MAME_FIXED: bits behind the point of the rows given to push()
  bool dilated = false;               // 1, 2, 4, 1, 2, 4, ... per loop
  Packed dw[2], w1[2], w2[2];         // one set per block, used in every loop
  const uint8_t *g = nullptr, *b = nullptr;  // float16 [blocks * loops, d]
  int layers() const { return blocks * loops; }
  int dilation(int t) const { return dilated ? 1 << (t / blocks % 3) : 1; }
};

#if MAME_FIXED
struct Term { uint16_t at; int16_t a; };  // an activation, and where its row of weights starts in the tile
struct TermRow { const Term *terms; const uint8_t *runs; int32_t sum; };  // runs: how many groups of terms until the sums must move, then 0
#endif

/// Working memory for the inner loops, shared by all models of an engine.
struct Scratch {
#if MAME_FIXED
  explicit Scratch(Heap &h) : norm(h, Mem::Fast), wide(h, Mem::Fast), size(h, Mem::Fast), affine(h, Mem::Fast), dw(h, Mem::Fast), terms(h, Mem::Fast), marks(h, Mem::Fast), tile(h, Mem::Fast) {}
  void release() { norm.free(); wide.free(); size.free(); affine.free(); dw.free(); terms.free(); marks.free(); tile.free(); }
  /// Makes x[0..n) the activations of a row for weights of so many bits. Returns the shift that was needed.
  int pick(int row, const int32_t *x, int n, int bits);
  /// out[w.cols] = x[w.rows] * w, for a few rows.
  void product(const Real *x, const Packed &w, float *out);
  /// The same for n rows in Q16, where the factors of the columns and offsets are in by (Q30) and plus.
  void product(const Real *x, int n, const Packed &w, const int32_t *by, const int32_t *plus, Real *out);
  Vec<int16_t> norm;
  Vec<int32_t> wide, size, affine;
  Vec<int8_t> dw;
  Vec<Term> terms;
  Vec<uint8_t> marks;
  Vec<uint32_t> tile;
  TermRow list[32];
  int width = 0;
#else
  explicit Scratch(Heap &h) : norm(h, Mem::Fast), wide(h, Mem::Fast), q(h, Mem::Fast), tile(h, Mem::Fast), dw(h, Mem::Fast), affine(h, Mem::Fast), cores(h) {}
  void release() { norm.free(); wide.free(); q.free(); tile.free(); dw.free(); affine.free(); }
  Vec<float> norm, wide;
  int16_t *codes() { return q.data() + kShift; }  // activations for multiply()
#if MAME_CORES > 1
  Weights weights() { return {{tile.data(), tile.data() + tile.size() / 2}, cores}; }
#else
  Weights weights() { return {{tile.data()}, cores}; }
#endif
  Vec<int16_t> q;
  Vec<Tile> tile;
  Vec<float> dw, affine;
  float scale[32];
  Cores cores;
#endif
  bool fit(const CnnSpec &s, int chunk);  // grows to what s needs
};

class CnnStream {
 public:
  CnnStream(Heap &h) : layers_(h), hist_(h, Mem::Fast), scale_(h, Mem::Fast) {}
  /// limit: the most rows that will ever be pushed, if that is small.
  bool init(const CnnSpec &spec, int chunk, int limit = 1 << 30);
  void reset();
  void release() { layers_.free(); hist_.free(); scale_.free(); }
  int chunk() const { return chunk_; }
  /// Takes n <= chunk rows. Writes the rows that are settled to out, which has
  /// room for chunk rows, and returns how many.
  int push(Scratch &s, const Real *h, int n, Real *out);
  /// After the last push: call until it returns 0.
  int finish(Scratch &s, Real *out);

 private:
  struct Layer { int dilation, at, have, end, done; };  // rows [end - have, end) are in hist_
  int step(Scratch &s, int t, const Real *h, int n, bool flush, Real *out);
  int forward(Scratch &s, int from, int n, Real *out);
  CnnSpec spec_;
  int chunk_ = 0, flushed_ = 0;
  Vec<Layer> layers_;
  using Kept = int16_t;  // times a scale for each row
  Vec<Kept> hist_;
  Vec<Real> scale_;
};
}  // namespace mame
