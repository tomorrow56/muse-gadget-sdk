// SPDX-License-Identifier: Apache-2.0
#include "optimize.h"
#include "cores.h"
#if MAME_CORES > 1
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace mame {
namespace {
constexpr size_t kStack = 4096, kState = (sizeof(StaticTask_t) + 15) & ~15u;
}

void Cores::start() {
  if (task_ || !room_.exact(kState + kStack)) { room_.heap().failed = false; return; }
  quit_ = false; state_ = 0;
  task_ = xTaskCreateStaticPinnedToCore(loop, "mame_tts", kStack, this, uxTaskPriorityGet(nullptr), (StackType_t *)(room_.data() + kState), (StaticTask_t *)(void *)room_.data(), !xPortGetCoreID());
}

void Cores::stop() {
  if (task_) {
    quit_ = true;
    xTaskNotifyGive((TaskHandle_t)task_);
    while (eTaskGetState((TaskHandle_t)task_) != eSuspended) vTaskDelay(1);  // then nothing uses its stack
    vTaskDelete((TaskHandle_t)task_);
    task_ = nullptr;
  }
  room_.free();
}

void Cores::loop(void *self) {
  Cores &p = *(Cores *)self;
  while (!p.quit_) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    int work = 1;
    if (p.state_.compare_exchange_strong(work, 2)) { p.call_(p.self_, 1); p.state_ = 0; }
  }
  for (;;) vTaskSuspend(nullptr);
}

void Cores::post() { state_ = 1; xTaskNotifyGive((TaskHandle_t)task_); }

void Cores::join() {
  int work = 1;
  if (state_.compare_exchange_strong(work, 0)) return;  // it never came
  // At most one piece is left. The delay is for a task that shares its core with this one.
  for (int spins = 0; state_; spins++) if (spins > 20000) vTaskDelay(1);
}
}  // namespace mame
#endif
