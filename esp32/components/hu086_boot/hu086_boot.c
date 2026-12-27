#include <stdatomic.h>
#include <string.h>
#include "sdkconfig.h"
#include "esp_image_format.h"
#include "esp_ota_ops.h"
#include "hu086_boot.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#if !CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT || !CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT
#error "HU-086 boot selection requires signed applications and signed update verification"
#endif

static atomic_bool menu_armed;
static atomic_flag boot_lock = ATOMIC_FLAG_INIT;

static void lock_boot(void)
{
    while (atomic_flag_test_and_set(&boot_lock)) vTaskDelay(1);
}

static void unlock_boot(void)
{
    atomic_flag_clear(&boot_lock);
}

static bool app_matches(const esp_partition_t *part, int subtype, const char *label, uint32_t offset, uint32_t size)
{
    return part && part->type == ESP_PARTITION_TYPE_APP && part->subtype == subtype &&
        !strcmp(part->label, label) && part->address == offset && part->size == size &&
        part->erase_size == 0x1000 && !part->encrypted && !part->readonly;
}

static esp_err_t layout(bool in_menu, const esp_partition_t **current, const esp_partition_t **target)
{
    const esp_partition_t *muse = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, "app0");
    const esp_partition_t *menu = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, "nes_menu");
    const esp_partition_t *nvs = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, "muse_nvs");
    *current = esp_ota_get_running_partition();
    *target = in_menu ? muse : menu;
    if (!app_matches(muse, ESP_PARTITION_SUBTYPE_APP_OTA_0, "app0", HU086_MUSE_OFFSET, HU086_MUSE_SIZE) ||
        !app_matches(menu, ESP_PARTITION_SUBTYPE_APP_OTA_1, "nes_menu", HU086_MENU_OFFSET, HU086_MENU_SIZE) ||
        !nvs || nvs->address != 0xf00000 || nvs->size != 0x10000 || nvs->erase_size != 0x1000 || nvs->encrypted || nvs->readonly ||
        !app_matches(*current, in_menu ? ESP_PARTITION_SUBTYPE_APP_OTA_1 : ESP_PARTITION_SUBTYPE_APP_OTA_0,
            in_menu ? "nes_menu" : "app0", in_menu ? HU086_MENU_OFFSET : HU086_MUSE_OFFSET,
            in_menu ? HU086_MENU_SIZE : HU086_MUSE_SIZE)) return ESP_ERR_INVALID_STATE;
    esp_app_desc_t description;
    esp_err_t err = esp_ota_get_partition_description(*current, &description);
    if (err != ESP_OK) return err;
    return strcmp(description.project_name, in_menu ? "hu086-nes-launcher" : "muse-gadget") ? ESP_ERR_INVALID_STATE : ESP_OK;
}

static esp_err_t valid_current(const esp_partition_t *part)
{
    esp_ota_img_states_t state;
    esp_err_t err = esp_ota_get_state_partition(part, &state);
    return err != ESP_OK ? err : state == ESP_OTA_IMG_VALID ? ESP_OK : ESP_ERR_INVALID_STATE;
}

static bool boot_is_current(const esp_partition_t *current)
{
    const esp_partition_t *boot = esp_ota_get_boot_partition();
    return boot && boot->address == current->address && boot->size == current->size && boot->subtype == current->subtype;
}

esp_err_t hu086_boot_confirm_menu(void)
{
    const esp_partition_t *current, *target;
    esp_err_t err = layout(true, &current, &target);
    if (err != ESP_OK) return err;
    if (!boot_is_current(current)) return ESP_ERR_INVALID_STATE;
    esp_image_metadata_t metadata = {0};
    const esp_partition_pos_t position = {.offset = current->address, .size = current->size};
    err = esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &position, &metadata);
    if (err != ESP_OK) return err;
    if (!metadata.image_len || metadata.image_len > HU086_MENU_SIZE - 0x1000) return ESP_ERR_INVALID_SIZE;
    err = esp_ota_mark_app_valid_cancel_rollback();
    return err == ESP_OK ? valid_current(current) : err;
}

static esp_err_t select_target(bool in_menu, bool require_valid)
{
    const esp_partition_t *current, *target;
    esp_err_t err = layout(in_menu, &current, &target);
    if (err != ESP_OK) return err;
    if (require_valid) {
        err = valid_current(current);
        if (err != ESP_OK) return err;
    }
    if (!boot_is_current(current)) return ESP_ERR_INVALID_STATE;
    esp_app_desc_t description;
    err = esp_ota_get_partition_description(target, &description);
    if (err != ESP_OK) return err;
    if (strcmp(description.project_name, in_menu ? "muse-gadget" : "hu086-nes-launcher")) return ESP_ERR_INVALID_STATE;
    return esp_ota_set_boot_partition(target);
}

esp_err_t hu086_boot_select_muse(void)
{
    lock_boot();
    esp_err_t err = select_target(true, true);
    unlock_boot();
    return err;
}

static esp_err_t select_menu(bool require_valid)
{
    lock_boot();
    esp_err_t err = atomic_load(&menu_armed) ? ESP_OK : select_target(false, require_valid);
    if (err == ESP_OK) atomic_store(&menu_armed, true);
    unlock_boot();
    return err;
}

esp_err_t hu086_boot_arm_menu(void)
{
    return select_menu(true);
}

esp_err_t hu086_boot_return_menu(void)
{
    return select_menu(false);
}

bool hu086_boot_menu_armed(void)
{
    return atomic_load(&menu_armed);
}

#if CONFIG_MUSE_HU086_NES_LAUNCHER
esp_err_t __real_esp_ota_mark_app_valid_cancel_rollback(void);
esp_err_t __real_esp_ota_mark_app_invalid_rollback(void);

esp_err_t __wrap_esp_ota_mark_app_valid_cancel_rollback(void)
{
    lock_boot();
    const esp_partition_t *current, *target;
    esp_err_t err = layout(false, &current, &target);
    if (err == ESP_OK) err = boot_is_current(current) ? __real_esp_ota_mark_app_valid_cancel_rollback() : valid_current(current);
    unlock_boot();
    return err;
}

esp_err_t __wrap_esp_ota_mark_app_invalid_rollback(void)
{
    lock_boot();
    const esp_partition_t *current, *target;
    esp_err_t err = layout(false, &current, &target);
    if (err == ESP_OK) err = boot_is_current(current) ? __real_esp_ota_mark_app_invalid_rollback() : ESP_ERR_INVALID_STATE;
    unlock_boot();
    return err;
}

esp_err_t __wrap_esp_ota_mark_app_invalid_rollback_and_reboot(void)
{
    esp_err_t err = __wrap_esp_ota_mark_app_invalid_rollback();
    if (err == ESP_OK) esp_restart();
    return err;
}
#endif
