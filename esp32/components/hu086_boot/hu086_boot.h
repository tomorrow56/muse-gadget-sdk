#pragma once
#include <stdbool.h>
#include "esp_err.h"

#define HU086_MUSE_OFFSET 0xb10000
#define HU086_MUSE_SIZE 0x370000
#define HU086_MENU_OFFSET 0xe80000
#define HU086_MENU_SIZE 0x80000

esp_err_t hu086_boot_confirm_menu(void);
esp_err_t hu086_boot_select_muse(void);
esp_err_t hu086_boot_arm_menu(void);
esp_err_t hu086_boot_return_menu(void);
bool hu086_boot_menu_armed(void);
