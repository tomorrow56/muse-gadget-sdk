// SPDX-License-Identifier: Apache-2.0
// Speaks in the background: one task makes samples, another one hands them to
// your output, with a buffer in between so that sentences follow without gaps.
// Needs FreeRTOS (ESP-IDF or Arduino).
#pragma once
#include "mame_tts.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct mame_tts_player mame_tts_player_t;

typedef struct {
  mame_tts_t *tts;            // used by the player only, from now on
  mame_tts_write_t write;     // plays samples, and blocks while the output is full
  void *user;                 // for write
  int buffer_ms;              // 0: 500, ESP32 600, ESP32-C3 1000
  int prebuffer_ms;           // collected before the first sample is played. 0: 120, ESP32 400, ESP32-C3 950
  int core;                   // of the task that makes samples, -1 for any
  int priority;               // of that task, 0: 4. The output task has one more
  int stack;                  // of that task in bytes, 0: 10240
} mame_tts_player_config_t;

typedef struct {
  uint32_t spoken, failed;    // texts
  uint32_t underruns;         // times the output had to wait in the middle of a text
  mame_tts_err_t last_error;
} mame_tts_player_stats_t;

mame_tts_err_t mame_tts_player_create(const mame_tts_player_config_t *config, mame_tts_player_t **out);
/// Stops, and frees the player but not the engine.
void mame_tts_player_destroy(mame_tts_player_t *p);

/// Adds a text to the queue and returns at once. Text and options are copied.
mame_tts_err_t mame_tts_player_say(mame_tts_player_t *p, const char *text, const mame_tts_options_t *options);
mame_tts_err_t mame_tts_player_say_kana(mame_tts_player_t *p, const char *kana, const mame_tts_options_t *options);

/// Forgets the queue and everything that has not been played.
void mame_tts_player_stop(mame_tts_player_t *p);
/// Whether something is waiting or being played.
bool mame_tts_player_busy(const mame_tts_player_t *p);
/// Waits until everything has been given to write. timeout_ms < 0: forever. False if it took longer.
bool mame_tts_player_wait(mame_tts_player_t *p, int timeout_ms);
void mame_tts_player_get_stats(const mame_tts_player_t *p, mame_tts_player_stats_t *out);

#ifdef __cplusplus
}
#endif
