/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Registers mame-tts-esp32 as the TTS provider (CONFIG_MUSE_MAME_TTS). The
 * engine speaks 24 kHz PCM on-device; its models are the files under
 * CONFIG_MUSE_MAME_TTS_MODEL_DIR, loaded once on first use. */
void muse_mame_tts_register(void);

/* The effective voice's name: the saved choice, else the build default. */
const char *muse_mame_tts_voice_name(void);

#ifdef __cplusplus
}
#endif
