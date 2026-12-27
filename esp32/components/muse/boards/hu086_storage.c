#include <stdatomic.h>
#include <string.h>
#include "esp_image_format.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#if CONFIG_NVS_ENCRYPTION || CONFIG_NVS_BDL_STACK
#error "HU-086 isolated storage requires the existing plaintext, partition-backed NVS configuration"
#endif

#define HU086_APP_OFFSET 0xb10000
#if CONFIG_MUSE_HU086_NES_LAUNCHER
#define HU086_APP_SIZE 0x370000
#else
#define HU086_APP_SIZE 0x3f0000
#endif
#define HU086_NVS_SIZE 0x10000
#define HU086_NVS_LABEL "muse_nvs"

static esp_partition_t s_nvs;
static bool s_prepared;
static atomic_flag s_prepare_lock = ATOMIC_FLAG_INIT;

esp_err_t __real_nvs_flash_init_partition_ptr(const esp_partition_t *partition);
esp_err_t __real_nvs_flash_deinit_partition(const char *label);
esp_err_t __real_nvs_open_from_partition(const char *label, const char *name, nvs_open_mode_t mode, nvs_handle_t *handle);
esp_err_t __real_nvs_entry_find(const char *label, const char *name, nvs_type_t type, nvs_iterator_t *iterator);
esp_err_t __real_nvs_get_stats(const char *label, nvs_stats_t *stats);

static bool own_label(const char *label)
{
    return !label || !strcmp(label, NVS_DEFAULT_PART_NAME) || !strcmp(label, HU086_NVS_LABEL);
}

static esp_err_t prepare(void)
{
    while (atomic_flag_test_and_set(&s_prepare_lock)) vTaskDelay(1);
    esp_err_t err = ESP_OK;
    if (!s_prepared) {
        const esp_partition_t *app = esp_ota_get_running_partition();
        const esp_partition_t *nvs = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, HU086_NVS_LABEL);
        if (!nvs || nvs->address != 0xf00000 || nvs->size != HU086_NVS_SIZE || nvs->encrypted || nvs->readonly || !app || app->type != ESP_PARTITION_TYPE_APP || app->subtype != ESP_PARTITION_SUBTYPE_APP_OTA_0 ||
            app->address != HU086_APP_OFFSET || app->size != HU086_APP_SIZE || strcmp(app->label, "app0") ||
            app->encrypted || app->readonly || app->erase_size != 0x1000) {
            err = ESP_ERR_INVALID_STATE;
        } else {
            esp_image_metadata_t metadata = {0};
            const esp_partition_pos_t position = { .offset = app->address, .size = app->size };
            err = esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &position, &metadata);
            if (err == ESP_OK && (metadata.image_len == 0 ||
                metadata.image_len > HU086_APP_SIZE - 0x1000)) {
                err = ESP_ERR_INVALID_SIZE;
            }
            if (err == ESP_OK) {
                s_nvs = *nvs;
                s_prepared = true;
            }
        }
    }
    atomic_flag_clear(&s_prepare_lock);
    return err;
}

esp_err_t __wrap_nvs_flash_init_partition(const char *label)
{
    if (!own_label(label)) return ESP_ERR_NOT_SUPPORTED;
    esp_err_t err = prepare();
    return err == ESP_OK ? __real_nvs_flash_init_partition_ptr(&s_nvs) : err;
}

esp_err_t __wrap_nvs_flash_init(void)
{
    return __wrap_nvs_flash_init_partition(HU086_NVS_LABEL);
}

esp_err_t __wrap_nvs_flash_init_partition_ptr(const esp_partition_t *partition)
{
    return partition && own_label(partition->label) ? __wrap_nvs_flash_init_partition(HU086_NVS_LABEL) : ESP_ERR_NOT_SUPPORTED;
}

esp_err_t __wrap_nvs_flash_erase_partition(const char *label)
{
    if (!own_label(label)) return ESP_ERR_NOT_SUPPORTED;
    esp_err_t err = prepare();
    if (err != ESP_OK) return err;
    err = __real_nvs_flash_deinit_partition(HU086_NVS_LABEL);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_INITIALIZED) return err;
    return esp_partition_erase_range(&s_nvs, 0, s_nvs.size);
}

esp_err_t __wrap_nvs_flash_erase(void)
{
    return __wrap_nvs_flash_erase_partition(HU086_NVS_LABEL);
}

esp_err_t __wrap_nvs_flash_erase_partition_ptr(const esp_partition_t *partition)
{
    return partition && own_label(partition->label) ? __wrap_nvs_flash_erase_partition(HU086_NVS_LABEL) : ESP_ERR_NOT_SUPPORTED;
}

esp_err_t __wrap_nvs_flash_deinit_partition(const char *label)
{
    return own_label(label) ? __real_nvs_flash_deinit_partition(HU086_NVS_LABEL) : ESP_ERR_NOT_SUPPORTED;
}

esp_err_t __wrap_nvs_flash_deinit(void)
{
    return __wrap_nvs_flash_deinit_partition(HU086_NVS_LABEL);
}

esp_err_t __wrap_nvs_open_from_partition(const char *label, const char *name, nvs_open_mode_t mode, nvs_handle_t *handle)
{
    return own_label(label) ? __real_nvs_open_from_partition(HU086_NVS_LABEL, name, mode, handle) : ESP_ERR_NOT_SUPPORTED;
}

esp_err_t __wrap_nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *handle)
{
    return __wrap_nvs_open_from_partition(HU086_NVS_LABEL, name, mode, handle);
}

esp_err_t __wrap_nvs_entry_find(const char *label, const char *name, nvs_type_t type, nvs_iterator_t *iterator)
{
    return own_label(label) ? __real_nvs_entry_find(HU086_NVS_LABEL, name, type, iterator) : ESP_ERR_NOT_SUPPORTED;
}

esp_err_t __wrap_nvs_get_stats(const char *label, nvs_stats_t *stats)
{
    return own_label(label) ? __real_nvs_get_stats(HU086_NVS_LABEL, stats) : ESP_ERR_NOT_SUPPORTED;
}
