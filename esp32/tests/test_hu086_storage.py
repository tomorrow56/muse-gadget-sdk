from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / 'components/muse/boards/hu086_storage.c'


class Hu086Storage(unittest.TestCase):
    def test_default_nvs_never_reaches_stock_storage(self):
        code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stddef.h>
#include <string.h>
#define CONFIG_NVS_ENCRYPTION 0
#define CONFIG_NVS_BDL_STACK 0
#define ESP_OK 0
#define ESP_ERR_INVALID_STATE 1
#define ESP_ERR_INVALID_SIZE 2
#define ESP_ERR_NOT_SUPPORTED 3
#define ESP_ERR_NVS_NOT_INITIALIZED 4
#define ESP_FAIL 5
#define ESP_PARTITION_TYPE_APP 0
#define ESP_PARTITION_TYPE_DATA 1
#define ESP_PARTITION_SUBTYPE_APP_OTA_0 16
#define ESP_PARTITION_SUBTYPE_DATA_NVS 2
#define ESP_IMAGE_VERIFY_SILENT 0
#define NVS_DEFAULT_PART_NAME "nvs"
#if CONFIG_MUSE_HU086_NES_LAUNCHER
#define TEST_APP_SIZE 0x370000
#else
#define TEST_APP_SIZE 0x3f0000
#endif
typedef int esp_err_t;
typedef int nvs_open_mode_t;
typedef int nvs_handle_t;
typedef int nvs_type_t;
typedef int nvs_iterator_t;
typedef int nvs_stats_t;
typedef struct {
    int type, subtype;
    uint32_t address, size, erase_size;
    char label[17];
    bool encrypted, readonly;
} esp_partition_t;
typedef struct { uint32_t image_len; } esp_image_metadata_t;
typedef struct { uint32_t offset, size; } esp_partition_pos_t;
static esp_partition_t running = {
    .type = 0, .subtype = 16, .address = 0xb10000, .size = TEST_APP_SIZE,
    .erase_size = 0x1000, .label = "app0",
};
static const esp_partition_t *esp_partition_find_first(int type, int subtype, const char *label) {
    static const esp_partition_t nvs = { .type = 1, .subtype = 2, .address = 0xf00000, .size = 0x10000,
                                       .erase_size = 0x1000, .label = "muse_nvs" };
    assert(type == 1 && subtype == 2 && !strcmp(label, "muse_nvs"));
    return &nvs;
}
static uint32_t image_len = 0x360000;
static int verify_error, deinit_error, inits, erases, opens;
static unsigned char stock_nvs[0x5000], private_nvs[0x10000];
static void vTaskDelay(int ticks) { (void)ticks; }
static const esp_partition_t *esp_ota_get_running_partition(void) { return &running; }
static int esp_image_verify(int mode, const esp_partition_pos_t *pos, esp_image_metadata_t *metadata) {
    assert(mode == ESP_IMAGE_VERIFY_SILENT && pos->offset == 0xb10000 && pos->size == TEST_APP_SIZE);
    metadata->image_len = image_len;
    return verify_error;
}
static int esp_partition_erase_range(const esp_partition_t *part, size_t offset, size_t size);
'''
        code += '\n'.join(line for line in SOURCE.read_text().splitlines() if not line.startswith('#include'))
        code += r'''
static void isolated(const esp_partition_t *part) {
    assert(part->type == 1 && part->subtype == 2 && part->address == 0xf00000);
    assert(part->size == 0x10000 && part->erase_size == 0x1000);
    assert(!strcmp(part->label, "muse_nvs"));
}
static int esp_partition_erase_range(const esp_partition_t *part, size_t offset, size_t size) {
    isolated(part);
    assert(offset == 0 && size == sizeof(private_nvs));
    memset(private_nvs, 255, size);
    erases++;
    return ESP_OK;
}
int __real_nvs_flash_init_partition_ptr(const esp_partition_t *part) { isolated(part); inits++; return ESP_OK; }
int __real_nvs_flash_deinit_partition(const char *label) { assert(!strcmp(label, "muse_nvs")); return deinit_error; }
int __real_nvs_open_from_partition(const char *label, const char *name, int mode, int *handle) {
    assert(!strcmp(label, "muse_nvs") && !strcmp(name, "homehub") && mode == 1);
    *handle = 42; opens++; return ESP_OK;
}
int __real_nvs_entry_find(const char *label, const char *name, int type, int *iterator) {
    assert(!strcmp(label, "muse_nvs") && !name && type == 0); *iterator = 7; return ESP_OK;
}
int __real_nvs_get_stats(const char *label, int *stats) { assert(!strcmp(label, "muse_nvs")); *stats = 8; return ESP_OK; }
int main(int argc, char **argv) {
    assert(argc == 2);
    memset(stock_nvs, 0xa5, sizeof(stock_nvs));
    memset(private_nvs, 0x55, sizeof(private_nvs));
    if (!strcmp(argv[1], "address")) running.address = 0x10000;
    if (!strcmp(argv[1], "size")) running.size = 0x800000;
    if (!strcmp(argv[1], "encrypted")) running.encrypted = true;
    if (!strcmp(argv[1], "readonly")) running.readonly = true;
    if (!strcmp(argv[1], "large")) image_len = TEST_APP_SIZE;
    if (!strcmp(argv[1], "other-layout")) running.size = TEST_APP_SIZE == 0x370000 ? 0x3f0000 : 0x370000;
    if (!strcmp(argv[1], "empty")) image_len = 0;
    if (!strcmp(argv[1], "verify")) verify_error = ESP_FAIL;
    if (strcmp(argv[1], "valid")) {
        assert(__wrap_nvs_flash_init() != ESP_OK);
        assert(__wrap_nvs_flash_erase() != ESP_OK);
        assert(!inits && !erases);
        return 0;
    }
    assert(__wrap_nvs_flash_init() == ESP_OK);
    assert(__wrap_nvs_flash_init_partition("nvs") == ESP_OK);
    esp_partition_t stock = { .label = "nvs", .address = 0x9000, .size = 0x5000 };
    assert(__wrap_nvs_flash_init_partition_ptr(&stock) == ESP_OK);
    assert(inits == 3 && stock.address == 0x9000 && stock.size == 0x5000);
    int handle, iterator, stats;
    assert(__wrap_nvs_open("homehub", 1, &handle) == ESP_OK && handle == 42);
    assert(__wrap_nvs_open_from_partition("nvs", "homehub", 1, &handle) == ESP_OK);
    assert(__wrap_nvs_open_from_partition("muse_nvs", "homehub", 1, &handle) == ESP_OK);
    assert(__wrap_nvs_entry_find("nvs", NULL, 0, &iterator) == ESP_OK && iterator == 7);
    assert(__wrap_nvs_get_stats(NULL, &stats) == ESP_OK && stats == 8);
    assert(__wrap_nvs_flash_erase() == ESP_OK);
    deinit_error = ESP_ERR_NVS_NOT_INITIALIZED;
    assert(__wrap_nvs_flash_erase_partition("nvs") == ESP_OK);
    assert(__wrap_nvs_flash_erase_partition_ptr(&stock) == ESP_OK);
    assert(erases == 3);
    deinit_error = ESP_FAIL;
    assert(__wrap_nvs_flash_erase() == ESP_FAIL && erases == 3);
    assert(__wrap_nvs_flash_erase_partition("vendor") == ESP_ERR_NOT_SUPPORTED);
    assert(__wrap_nvs_flash_init_partition("vendor") == ESP_ERR_NOT_SUPPORTED);
    assert(__wrap_nvs_open_from_partition("vendor", "homehub", 1, &handle) == ESP_ERR_NOT_SUPPORTED);
    assert(opens == 3);
    for (size_t i = 0; i < sizeof(stock_nvs); i++) assert(stock_nvs[i] == 0xa5);
    for (size_t i = 0; i < sizeof(private_nvs); i++) assert(private_nvs[i] == 0xff);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            exe = str(Path(tmp) / 'storage')
            for nes in (0, 1):
                subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                                f'-DCONFIG_MUSE_HU086_NES_LAUNCHER={nes}', '-x', 'c', '-', '-o', exe],
                               input=code, text=True, check=True)
                for scenario in ('valid', 'address', 'size', 'other-layout', 'encrypted', 'readonly', 'large', 'empty', 'verify'):
                    with self.subTest(nes=nes, scenario=scenario):
                        subprocess.run([exe, scenario], check=True)


if __name__ == '__main__':
    unittest.main()
