// SPDX-License-Identifier: Apache-2.0
#include "mame_tts_player.h"

#if defined(ESP_PLATFORM)
#include <atomic>
#include <new>
#include <string.h>
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"

namespace {
struct Item { char *text; bool kana; uint32_t round; mame_tts_options_t options; };
constexpr int kQueue = 16, kBlock = 240;  // 10 ms
#if CONFIG_IDF_TARGET_ESP32C3
constexpr int kBufferMs = 1000, kPrebufferMs = 950;  // slower than real time: a head start
#elif CONFIG_IDF_TARGET_ESP32
constexpr int kBufferMs = 600, kPrebufferMs = 400;   // just faster than real time
#else
constexpr int kBufferMs = 500, kPrebufferMs = 120;   // longer than it takes to make the next 170 ms
#endif
}  // namespace

struct mame_tts_player {
  mame_tts_player_config_t c;
  QueueHandle_t queue = nullptr;
  StreamBufferHandle_t samples = nullptr;
  StaticStreamBuffer_t samples_state;
  uint8_t *storage = nullptr;
  SemaphoreHandle_t ended = nullptr;
  std::atomic<uint32_t> round{0};     // stop() starts a new one
  std::atomic<int> waiting{0};        // texts that are not finished
  std::atomic<bool> making{false}, sounding{false}, playing{false}, quit{false};
  std::atomic<uint32_t> underruns{0}, spoken{0}, failed{0};
  std::atomic<int> last_error{0};
  uint32_t current = 0;               // round of the text being made
};

namespace {
bool put(void *user, const int16_t *pcm, size_t n) {
  auto *p = (mame_tts_player *)user;
  const uint8_t *b = (const uint8_t *)pcm;
  size_t left = n * 2;
  p->sounding = true;
  while (left) {
    if (p->round != p->current || p->quit) return false;
    const size_t sent = xStreamBufferSend(p->samples, b, left, pdMS_TO_TICKS(20));
    b += sent; left -= sent;
  }
  return true;
}

void make(void *arg) {
  auto *p = (mame_tts_player *)arg;
  while (!p->quit) {
    Item i;
    if (!xQueueReceive(p->queue, &i, pdMS_TO_TICKS(50))) continue;
    if (i.round == p->round && !p->quit) {
      p->current = i.round; p->sounding = false; p->making = true;
      const mame_tts_err_t e = (i.kana ? mame_tts_speak_kana : mame_tts_speak)(p->c.tts, i.text, &i.options, put, p);
      p->making = false;
      if (e && e != MAME_TTS_CANCELLED) { p->failed++; p->last_error = e; } else p->spoken++;
    }
    heap_caps_free(i.text);
    p->waiting--;
  }
  xSemaphoreGive(p->ended);
  vTaskDelete(nullptr);
}

void play(void *arg) {
  auto *p = (mame_tts_player *)arg;
  const size_t enough = (size_t)p->c.prebuffer_ms * MAME_TTS_SAMPLE_RATE / 1000 * 2;
  int16_t block[kBlock]; size_t have = 0;  // bytes; a send may end inside a sample
  uint32_t round = p->round;
  bool flowing = false;
  while (!p->quit) {
    if (round != p->round) {  // throw away what was made before stop()
      if (p->making && p->current != p->round) { xStreamBufferReceive(p->samples, block, sizeof block, 1); continue; }
      if (p->current != p->round) while (xStreamBufferReceive(p->samples, block, sizeof block, 0)) {}
      round = p->round; have = 0; flowing = false;
    }
    const size_t ready = xStreamBufferBytesAvailable(p->samples);
    if (!flowing) {
      if (!ready || (ready < enough && p->making)) { p->playing = ready || have; vTaskDelay(1); continue; }
      flowing = true;
    }
    p->playing = true;
    if (!ready && p->making) { if (p->sounding) p->underruns++; flowing = false; continue; }
    if (!ready && !p->waiting) { flowing = false; p->playing = false; continue; }
    have += xStreamBufferReceive(p->samples, (uint8_t *)block + have, sizeof block - have, 1);
    const size_t n = have / 2;
    if (n && !p->c.write(p->c.user, block, n)) mame_tts_player_stop(p);
    if (have & 1) { block[0] = 0; ((uint8_t *)block)[0] = ((uint8_t *)block)[have - 1]; have = 1; } else have = 0;
  }
  xSemaphoreGive(p->ended);
  vTaskDelete(nullptr);
}

mame_tts_err_t add(mame_tts_player *p, const char *text, const mame_tts_options_t *o, bool kana) {
  static const mame_tts_options_t kDefault = MAME_TTS_OPTIONS_DEFAULT();
  if (!p || !text) return MAME_TTS_ERR_ARG;
  const size_t n = strlen(text) + 1;
  Item i{(char *)heap_caps_malloc_prefer(n, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_8BIT), kana, p->round, o ? *o : kDefault};
  if (!i.text) return MAME_TTS_ERR_MEMORY;
  memcpy(i.text, text, n);
  p->waiting++;
  if (xQueueSend(p->queue, &i, 0)) return MAME_TTS_OK;
  p->waiting--;
  heap_caps_free(i.text);
  return MAME_TTS_ERR_BUSY;
}
}  // namespace

extern "C" {

mame_tts_err_t mame_tts_player_create(const mame_tts_player_config_t *c, mame_tts_player_t **out) {
  if (!out) return MAME_TTS_ERR_ARG;
  *out = nullptr;
  if (!c || !c->tts || !c->write || c->buffer_ms < 0 || c->buffer_ms > 60000 || c->prebuffer_ms < 0) return MAME_TTS_ERR_ARG;
  auto *p = new (std::nothrow) mame_tts_player;
  if (!p) return MAME_TTS_ERR_MEMORY;
  p->c = *c;
  if (!p->c.buffer_ms) p->c.buffer_ms = kBufferMs;
  if (!p->c.prebuffer_ms) p->c.prebuffer_ms = kPrebufferMs;
  if (p->c.prebuffer_ms > p->c.buffer_ms - 20) p->c.prebuffer_ms = p->c.buffer_ms > 40 ? p->c.buffer_ms - 20 : p->c.buffer_ms / 2;
  if (!p->c.priority) p->c.priority = 4;
  if (p->c.core >= portNUM_PROCESSORS) p->c.core = -1;  // the ESP32-C3 has one
  if (!p->c.stack) p->c.stack = 10240;
  const size_t bytes = (size_t)p->c.buffer_ms * MAME_TTS_SAMPLE_RATE / 1000 * 2;
  p->storage = (uint8_t *)heap_caps_malloc_prefer(bytes + 1, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_8BIT);
  p->queue = xQueueCreate(kQueue, sizeof(Item));
  p->ended = xSemaphoreCreateCounting(2, 0);
  if (p->storage) p->samples = xStreamBufferCreateStatic(bytes, 1, p->storage, &p->samples_state);
  int tasks = 0;
  if (p->samples && p->queue && p->ended) {
    if (xTaskCreatePinnedToCore(play, "tts_play", 4096, p, p->c.priority + 1, nullptr, tskNO_AFFINITY) == pdPASS) tasks++;
    if (tasks && xTaskCreatePinnedToCore(make, "tts_make", p->c.stack, p, p->c.priority, nullptr, p->c.core < 0 ? tskNO_AFFINITY : p->c.core) == pdPASS) tasks++;
  }
  if (tasks == 2) { *out = p; return MAME_TTS_OK; }
  p->quit = true;
  while (tasks--) xSemaphoreTake(p->ended, portMAX_DELAY);
  if (p->queue) vQueueDelete(p->queue);
  if (p->ended) vSemaphoreDelete(p->ended);
  heap_caps_free(p->storage);
  delete p;
  return MAME_TTS_ERR_MEMORY;
}

void mame_tts_player_destroy(mame_tts_player_t *p) {
  if (!p) return;
  mame_tts_player_stop(p);
  p->quit = true;
  for (int i = 0; i < 2; i++) xSemaphoreTake(p->ended, portMAX_DELAY);
  Item i;
  while (xQueueReceive(p->queue, &i, 0)) heap_caps_free(i.text);
  vQueueDelete(p->queue); vSemaphoreDelete(p->ended); vStreamBufferDelete(p->samples);
  heap_caps_free(p->storage);
  delete p;
}

mame_tts_err_t mame_tts_player_say(mame_tts_player_t *p, const char *text, const mame_tts_options_t *o) { return add(p, text, o, false); }
mame_tts_err_t mame_tts_player_say_kana(mame_tts_player_t *p, const char *kana, const mame_tts_options_t *o) { return add(p, kana, o, true); }

void mame_tts_player_stop(mame_tts_player_t *p) { if (p) { p->round++; mame_tts_stop(p->c.tts); } }

bool mame_tts_player_busy(const mame_tts_player_t *p) { return p && (p->waiting > 0 || p->playing || xStreamBufferBytesAvailable(p->samples)); }

bool mame_tts_player_wait(mame_tts_player_t *p, int timeout_ms) {
  const TickType_t start = xTaskGetTickCount();
  while (mame_tts_player_busy(p)) {
    if (timeout_ms >= 0 && xTaskGetTickCount() - start >= pdMS_TO_TICKS(timeout_ms)) return false;
    vTaskDelay(1);
  }
  return true;
}

void mame_tts_player_get_stats(const mame_tts_player_t *p, mame_tts_player_stats_t *o) {
  if (p && o) *o = {p->spoken, p->failed, p->underruns, (mame_tts_err_t)p->last_error.load()};
}
}
#endif
