/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 * SPDX-License-Identifier: Apache-2.0
 */

#include "muse_mame_tts.h"
#include "muse_tts.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include "sdkconfig.h"
extern "C" {
#include "muse_settings.h"
}
#include "mame_tts.h"
#include "driver/sdmmc_host.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

static const char *TAG = "muse_mame_tts";
static constexpr size_t TEXT_MAX = 1024;
static constexpr size_t PCM_RING = 96 * 1024;      /* ~2 s of 24 kHz s16 */
static constexpr int VOICE =
#if CONFIG_MUSE_MAME_TTS_VOICE_MIO
    MAME_TTS_MIO;
#elif CONFIG_MUSE_MAME_TTS_VOICE_HEART
    MAME_TTS_HEART;
#elif CONFIG_MUSE_MAME_TTS_VOICE_MICHAEL
    MAME_TTS_MICHAEL;
#else
    MAME_TTS_YAMATO;
#endif

/* The engine and its model blobs, made on first use and kept. */
static mame_tts_t *s_tts;
static bool s_tts_failed;
static void *s_blobs[3];

static bool mount_sd(void)
{
#if CONFIG_MUSE_MAME_TTS_SD
    static bool mounted;
    if (mounted) {
        return true;
    }
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 1;
    slot.clk = static_cast<gpio_num_t>(CONFIG_MUSE_MAME_TTS_SD_CLK);
    slot.cmd = static_cast<gpio_num_t>(CONFIG_MUSE_MAME_TTS_SD_CMD);
    slot.d0 = static_cast<gpio_num_t>(CONFIG_MUSE_MAME_TTS_SD_D0);
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    esp_vfs_fat_sdmmc_mount_config_t mount = {};
    mount.format_if_mount_failed = false;
    mount.max_files = 4;
    static sdmmc_card_t *card;
    esp_err_t err = esp_vfs_fat_sdmmc_mount("/sdcard", &host, &slot, &mount, &card);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SD mount: %s", esp_err_to_name(err));
        return false;
    }
    mounted = true;
    return true;
#else
    return false;
#endif
}

static bool load_blob(const char *name, mame_tts_blob_t *blob, void **keep)
{
    char path[96];
    snprintf(path, sizeof(path), "%s/%s", CONFIG_MUSE_MAME_TTS_MODEL_DIR, name);
    FILE *f = fopen(path, "rb");
    if (!f) {
        ESP_LOGW(TAG, "model file missing: %s", path);
        return false;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *data = size > 0 ? static_cast<uint8_t *>(
        heap_caps_aligned_alloc(16, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)) : nullptr;
    bool ok = data && fread(data, 1, size, f) == (size_t)size;
    fclose(f);
    if (!ok) {
        ESP_LOGW(TAG, "model file unreadable: %s", path);
        free(data);
        return false;
    }
    blob->data = data;
    blob->size = size;
    *keep = data;
    return true;
}

static bool ensure_engine(void)
{
    if (s_tts) {
        return true;
    }
    if (s_tts_failed || !mount_sd()) {
        return false;
    }
    mame_tts_config_t cfg = {};
    bool loaded = load_blob("chibi-tts-looped-cnn.bin", &cfg.voice, &s_blobs[0]) &&
                  load_blob("mame-yomi.bin", &cfg.yomi, &s_blobs[1]) &&
                  load_blob("english.bin", &cfg.english, &s_blobs[2]);
    if (loaded) {
        cfg.models_in_flash = true;   /* the blobs are already in PSRAM */
        loaded = mame_tts_create(&cfg, &s_tts) == MAME_TTS_OK;
    }
    if (!loaded) {
        ESP_LOGE(TAG, "engine unavailable (put the three model files in %s)",
                 CONFIG_MUSE_MAME_TTS_MODEL_DIR);
        for (void *blob : s_blobs) {
            free(blob);
        }
        memset(s_blobs, 0, sizeof(s_blobs));
        s_tts_failed = true;
        return false;
    }
    ESP_LOGI(TAG, "engine ready (voice %d, 24 kHz PCM)", VOICE);
    return true;
}

struct job_t {
    char text[TEXT_MAX];
    std::atomic<bool> cancel{false};
    std::atomic<bool> done{false};
    std::atomic<bool> failed{false};
    std::atomic<unsigned> underruns{0};
    StreamBufferHandle_t pcm = nullptr;
};
/* Only the chat task touches this pointer. Workers only touch their job. */
static job_t *s_job;

static void release_job(void)
{
    vStreamBufferDelete(s_job->pcm);
    delete s_job;
    s_job = nullptr;
}

static void muse_mame_tts_cancel(void)
{
    if (s_job) {
        s_job->cancel.store(true);
        if (s_job->done.load(std::memory_order_acquire)) release_job();
    }
}

static bool muse_mame_tts_start(const char *text)
{
    muse_mame_tts_cancel();
    if (!muse_settings_speaker_on() || muse_settings_volume() == 0) {
        return false;
    }
    if (s_job || !text || !*text || strlen(text) >= TEXT_MAX || !ensure_engine()) {
        return false;
    }
    s_job = new (std::nothrow) job_t;
    if (!s_job) {
        return false;
    }
    s_job->pcm = xStreamBufferCreateWithCaps(PCM_RING, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    memcpy(s_job->text, text, strlen(text) + 1);
    auto body = [](void *arg) {
        auto *job = static_cast<job_t *>(arg);
        mame_tts_options_t options = MAME_TTS_OPTIONS_DEFAULT();
        const int chosen = muse_settings_mame_voice();
        options.voice = chosen >= 0 ? chosen : VOICE;
        options.volume = 1.0f;
        auto write = [](void *user, const int16_t *pcm, size_t samples) {
            auto *j = static_cast<job_t *>(user);
            size_t bytes = samples * sizeof(int16_t), sent = 0;
            while (sent < bytes && !j->cancel.load()) {
                sent += xStreamBufferSend(j->pcm, reinterpret_cast<const uint8_t *>(pcm) + sent,
                                          bytes - sent, pdMS_TO_TICKS(100));
            }
            return sent == bytes;
        };
        mame_tts_err_t err = mame_tts_speak(s_tts, job->text, &options, write, job);
        mame_tts_stats_t st;
        mame_tts_get_stats(s_tts, &st);
        ESP_LOGI(TAG, "synth: %u samples, %d sentences, %lld ms (audio %u ms, first %lld ms, "
                 "text %lld enc %lld dec %lld voc %lld write %lld), %u underruns",
                 (unsigned)st.samples, (int)st.sentences, (long long)(st.total_us / 1000),
                 (unsigned)(st.samples * 1000 / 24000), (long long)(st.first_audio_us / 1000),
                 (long long)(st.text_us / 1000), (long long)(st.encoder_us / 1000),
                 (long long)(st.decoder_us / 1000), (long long)(st.vocoder_us / 1000),
                 (long long)(st.write_us / 1000), job->underruns.load());
        if (err != MAME_TTS_OK && err != MAME_TTS_CANCELLED) {
            ESP_LOGW(TAG, "synthesis failed: %d", (int)err);
            job->failed.store(true);
        }
        job->done.store(true, std::memory_order_release);
        vTaskDeleteWithCaps(nullptr);
    };
    if (!s_job->pcm ||
        xTaskCreatePinnedToCoreWithCaps(body, "mame_tts", 12 * 1024, s_job, 8, nullptr, 1,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        if (s_job->pcm) {
            vStreamBufferDelete(s_job->pcm);
            s_job->pcm = nullptr;
        }
        delete s_job;
        s_job = nullptr;
        return false;
    }
    return true;
}

static muse_tts_state_t muse_mame_tts_state(void)
{
    if (!s_job || s_job->cancel.load()) {
        return MUSE_TTS_IDLE;
    }
    if (!s_job->done.load(std::memory_order_acquire)) {
        return MUSE_TTS_RUNNING;
    }
    return s_job->failed.load() ? MUSE_TTS_FAILED : MUSE_TTS_DONE;
}

static size_t muse_mame_tts_read(uint8_t *out, size_t cap)
{
    muse_tts_state_t state = muse_mame_tts_state();
    if (state == MUSE_TTS_FAILED) {
        release_job();
        return 0;
    }
    if (!s_job) {
        return 0;
    }
    size_t n = cap ? xStreamBufferReceive(s_job->pcm, out, cap, 0) : 0;
    if (!n) {
        if (s_job->done.load(std::memory_order_acquire)) {
            release_job();
        } else {
            s_job->underruns++;
        }
    }
    return n;
}

const char *muse_mame_tts_voice_name(void)
{
    const int chosen = muse_settings_mame_voice();
    return mame_tts_voice_name(chosen >= 0 ? chosen : VOICE);
}

void muse_mame_tts_register(void)
{
    static const muse_tts_provider_t provider = {
        .start = muse_mame_tts_start,
        .read = muse_mame_tts_read,
        .state = muse_mame_tts_state,
        .cancel = muse_mame_tts_cancel,
        .pcm_rate = 24000,
    };
    muse_tts_set_provider(&provider);
}
