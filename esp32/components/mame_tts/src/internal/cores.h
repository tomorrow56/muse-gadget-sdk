// SPDX-License-Identifier: Apache-2.0
// The other core of the ESP32, for the time of one call. The work is cut into pieces that
// both cores take until none is left. So the result does not depend on who did what, and a
// core that is busy with something else holds nothing up for longer than one piece.
#pragma once
#include "optimize.h"
#include "port.h"
#include <atomic>
#include <type_traits>

#if CONFIG_IDF_TARGET_ESP32 && !CONFIG_FREERTOS_UNICORE && !CONFIG_MAME_TTS_ONE_CORE && !defined(MAME_TTS_ONE_CORE)
#define MAME_CORES 2
#else
#define MAME_CORES 1
#endif

namespace mame {

class Cores {
 public:
  explicit Cores(Heap &h) : room_(h, Mem::Fast) {}
  ~Cores() { stop(); }
#if MAME_CORES > 1
  /// Starts a task on the other core with the priority of this one. Without room for it,
  /// everything runs here.
  void start();
  void stop();
  /// f(0) here and maybe f(1) on the other core. Returns when both are done.
  template <class F> void share(F &&f) {
    if (!task_) return f(0);
    call_ = [](void *g, int who) { (*(typename std::remove_reference<F>::type *)g)(who); }; self_ = (void *)&f;
    post();
    f(0);
    join();
  }

 private:
  static void loop(void *self);
  void post();
  void join();
  void *task_ = nullptr;
  void (*call_)(void *, int) = nullptr;
  void *self_ = nullptr;
  std::atomic<int> state_{0};  // 1: there is work, 2: the other core is at it
  std::atomic<bool> quit_{false};
#else
  void stop() {}
  template <class F> void share(F &&f) { f(0); }

 private:
#endif
  Vec<uint8_t> room_;  // stack and state of the task
};
}  // namespace mame
