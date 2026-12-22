/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Register the WaveNet provider before starting the Muse session. */
void muse_google_tts_register(void);
/* Fixed sentence, for the voice task's idle-only test. Caller frees the MP3. */
uint8_t *muse_google_tts_fetch_test(size_t *len);
#ifdef __cplusplus
}
#endif
