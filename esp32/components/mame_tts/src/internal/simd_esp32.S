// SPDX-License-Identifier: Apache-2.0
// The ESP32 multiplies two 16-bit numbers, adds the product to a 40-bit register and loads the
// next two numbers in one cycle (the MAC16 option of the Xtensa LX6). But a number can only be
// used three instructions after its load. So the activations start in the middle of a 32-bit
// word: then a weight and an activation never run out in the same instruction.
#if defined(ESP_PLATFORM)
#include "sdkconfig.h"
#endif
#if CONFIG_IDF_TARGET_ESP32 && !defined(MAME_TTS_NO_SIMD)

// void mame_dot8_esp32(const int16_t *a, const int16_t *w, int k, int32_t *out)
// Here the weights of one column follow each other: w[8][k]. k is a multiple of 4, w is a
// multiple of 4 and a is one plus 2. Reads 2 bytes before a and up to 10 past both.
    .section .iram1.mame_dot8_esp32, "ax", @progbits
    .align 4
    .global mame_dot8_esp32
    .type mame_dot8_esp32, @function
mame_dot8_esp32:
    entry a1, 16
    srli a8, a4, 2
    movi.n a9, 0
    addi a2, a2, -6
    addi a3, a3, -4
    movi.n a10, 8
1:
    mov.n a6, a2
    mov.n a7, a3
    ldinc m0, a7
    ldinc m2, a6
    wsr.acclo a9
    wsr.acchi a9
    ldinc m1, a7
    ldinc m3, a6
    loopnez a8, 2f
    mula.dd.lh.ldinc m2, a6, m0, m2
    mula.dd.hl.ldinc m0, a7, m0, m3
    mula.dd.lh.ldinc m3, a6, m1, m3
    mula.dd.hl.ldinc m1, a7, m1, m2
2:
    addx2 a3, a4, a3
    rsr.acclo a11
    addi.n a10, a10, -1
    s32i.n a11, a5, 0
    addi.n a5, a5, 4
    bnez.n a10, 1b
    retw.n
    .size mame_dot8_esp32, . - mame_dot8_esp32
#endif
