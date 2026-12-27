#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

void hu086_display_init(void);
void hu086_text_screen(const char *title, const char *const *rows, size_t count, size_t selected);
void hu086_nes_frame(const uint8_t *const *lines, const uint16_t *palette);
unsigned hu086_buttons(void);
void hu086_power_poll(void);
void hu086_audio_init(void);
void hu086_audio_write(const int16_t *mono, size_t count);
void hu086_audio_stop(void);
void hu086_nes_run(const char *path);
