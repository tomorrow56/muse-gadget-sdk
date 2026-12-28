from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
BOOT = ROOT / 'components/hu086_boot'


class Hu086Boot(unittest.TestCase):
    def test_standard_verified_selection_and_health_order(self):
        code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include <string.h>
#define CONFIG_MUSE_HU086_NES_LAUNCHER 1
#define CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT 1
#define CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT 1
#define ESP_OK 0
#define ESP_FAIL 1
#define ESP_ERR_INVALID_STATE 2
#define ESP_ERR_INVALID_SIZE 3
#define ESP_PARTITION_TYPE_APP 0
#define ESP_PARTITION_TYPE_DATA 1
#define ESP_PARTITION_SUBTYPE_APP_OTA_0 16
#define ESP_PARTITION_SUBTYPE_APP_OTA_1 17
#define ESP_PARTITION_SUBTYPE_DATA_NVS 2
#define ESP_IMAGE_VERIFY_SILENT 0
#define ESP_OTA_IMG_NEW 0
#define ESP_OTA_IMG_PENDING_VERIFY 1
#define ESP_OTA_IMG_VALID 2
typedef int esp_err_t;
typedef int esp_ota_img_states_t;
typedef struct {
    int type, subtype;
    uint32_t address, size, erase_size;
    char label[17];
    bool encrypted, readonly;
} esp_partition_t;
typedef struct { char project_name[32]; } esp_app_desc_t;
typedef struct { uint32_t offset, size; } esp_partition_pos_t;
typedef struct { uint32_t image_len; } esp_image_metadata_t;
static esp_partition_t muse = {0, 16, 0xb10000, 0x3f0000, 0x1000, "app0", false, false};
static esp_partition_t menu = {0, 17, 0xf10000, 0x80000, 0x1000, "nes_menu", false, false};
static esp_partition_t nvs = {1, 2, 0xf00000, 0x10000, 0x1000, "muse_nvs", false, false};
static const esp_partition_t *running, *boot;
static int state = ESP_OTA_IMG_VALID, sets, marks, signature_error, state_error, mark_error, descriptor_error;
static bool wrong_project, too_large;
static int invalidations, restarts;
static void vTaskDelay(int ticks) { (void)ticks; }
static void esp_restart(void) { restarts++; }
static const esp_partition_t *esp_ota_get_running_partition(void) { return running; }
static const esp_partition_t *esp_ota_get_boot_partition(void) { return boot; }
static const esp_partition_t *esp_partition_find_first(int type, int subtype, const char *label) {
    const esp_partition_t *all[] = {&muse, &menu, &nvs};
    for (unsigned i = 0; i < 3; i++) {
        if (all[i]->type == type && all[i]->subtype == subtype && !strcmp(all[i]->label, label)) return all[i];
    }
    return NULL;
}
static int esp_ota_get_partition_description(const esp_partition_t *part, esp_app_desc_t *description) {
    strcpy(description->project_name, wrong_project ? "unexpected" : part == &muse ? "muse-gadget" : "hu086-nes-launcher");
    return descriptor_error;
}
static int esp_ota_get_state_partition(const esp_partition_t *part, int *out) {
    assert(part == running); *out = state; return state_error;
}
static int esp_image_verify(int mode, const esp_partition_pos_t *pos, esp_image_metadata_t *metadata) {
    assert(mode == ESP_IMAGE_VERIFY_SILENT && pos->offset == menu.address && pos->size == menu.size);
    metadata->image_len = too_large ? menu.size : 0x71000;
    return signature_error;
}
int __real_esp_ota_mark_app_valid_cancel_rollback(void) {
    assert(boot == running);
    marks++;
    if (mark_error) return mark_error;
    state = ESP_OTA_IMG_VALID;
    return ESP_OK;
}
static int esp_ota_mark_app_valid_cancel_rollback(void) { return __real_esp_ota_mark_app_valid_cancel_rollback(); }
int __real_esp_ota_mark_app_invalid_rollback(void) {
    assert(boot == running); invalidations++; return ESP_OK;
}
static int esp_ota_set_boot_partition(const esp_partition_t *part) {
    assert((running == &muse && part == &menu) || (running == &menu && part == &muse));
    sets++;
    if (signature_error) return signature_error;
    boot = part;
    return ESP_OK;
}
'''
        code += '\n'.join(line for line in (BOOT / 'hu086_boot.h').read_text().splitlines()
                          if not line.startswith(('#include', '#pragma')))
        code += '\n'.join(line for line in (BOOT / 'hu086_boot.c').read_text().splitlines()
                          if not line.startswith('#include'))
        code += r'''
int main(int argc, char **argv) {
    assert(argc == 2);
    bool is_menu = !strncmp(argv[1], "menu", 4);
    running = boot = is_menu ? &menu : &muse;
    if (strstr(argv[1], "size")) muse.size = 0x370000;
    if (strstr(argv[1], "address")) menu.address += 0x10000;
    if (strstr(argv[1], "missing")) strcpy(menu.label, "wrong");
    if (strstr(argv[1], "nvs")) nvs.address = 0x9000;
    if (strstr(argv[1], "readonly")) menu.readonly = true;
    if (strstr(argv[1], "encrypted")) muse.encrypted = true;
    if (strstr(argv[1], "project")) wrong_project = true;
    if (strstr(argv[1], "descriptor")) descriptor_error = ESP_FAIL;
    if (strstr(argv[1], "signature")) signature_error = ESP_FAIL;
    if (strstr(argv[1], "pending")) state = ESP_OTA_IMG_PENDING_VERIFY;
    if (strstr(argv[1], "state-error")) state_error = ESP_FAIL;
    if (strstr(argv[1], "mark-error")) mark_error = ESP_FAIL;
    if (strstr(argv[1], "large")) too_large = true;
    if (is_menu) {
        if (!strcmp(argv[1], "menu-valid")) {
            state = ESP_OTA_IMG_PENDING_VERIFY;
            assert(hu086_boot_confirm_menu() == ESP_OK);
            assert(marks == 1 && sets == 0 && state == ESP_OTA_IMG_VALID);
            assert(hu086_boot_select_muse() == ESP_OK && sets == 1 && boot == &muse);
        } else if (!strcmp(argv[1], "menu-pending")) {
            assert(hu086_boot_select_muse() != ESP_OK && !sets && !marks);
        } else {
            assert(hu086_boot_confirm_menu() != ESP_OK);
            assert(!sets);
        }
    } else if (!strcmp(argv[1], "muse-manual-pending")) {
        assert(state == ESP_OTA_IMG_PENDING_VERIFY);
        assert(hu086_boot_return_menu() == ESP_OK && sets == 1 && boot == &menu);
        assert(hu086_boot_menu_armed() && !marks && state == ESP_OTA_IMG_PENDING_VERIFY);
        assert(__wrap_esp_ota_mark_app_valid_cancel_rollback() != ESP_OK);
        assert(__wrap_esp_ota_mark_app_invalid_rollback_and_reboot() != ESP_OK);
        assert(!marks && !invalidations && !restarts && state == ESP_OTA_IMG_PENDING_VERIFY);
    } else if (!strcmp(argv[1], "muse-current-pending")) {
        assert(__wrap_esp_ota_mark_app_valid_cancel_rollback() == ESP_OK);
        assert(marks == 1 && state == ESP_OTA_IMG_VALID && sets == 0);
        assert(hu086_boot_arm_menu() == ESP_OK && sets == 1);
        assert(__wrap_esp_ota_mark_app_valid_cancel_rollback() == ESP_OK && marks == 1);
        assert(__wrap_esp_ota_mark_app_invalid_rollback_and_reboot() != ESP_OK);
        assert(!invalidations && !restarts);
    } else if (!strcmp(argv[1], "muse-current-rollback")) {
        assert(__wrap_esp_ota_mark_app_invalid_rollback_and_reboot() == ESP_OK);
        assert(invalidations == 1 && restarts == 1 && !marks && !sets);
    } else if (!strcmp(argv[1], "muse-valid")) {
        assert(!hu086_boot_menu_armed());
        assert(hu086_boot_arm_menu() == ESP_OK && sets == 1 && boot == &menu);
        assert(hu086_boot_menu_armed());
        assert(hu086_boot_arm_menu() == ESP_OK && sets == 1);
        assert(!marks);
    } else {
        assert(hu086_boot_arm_menu() != ESP_OK && !hu086_boot_menu_armed());
        assert(!marks);
        if (!strstr(argv[1], "signature")) assert(!sets);
    }
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            exe = str(Path(tmp) / 'boot')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-x', 'c', '-', '-o', exe],
                           input=code, text=True, check=True, capture_output=True)
            for scenario in ('muse-valid', 'muse-size', 'muse-address', 'muse-missing', 'muse-nvs',
                             'muse-readonly', 'muse-encrypted', 'muse-project', 'muse-descriptor',
                             'muse-signature', 'muse-pending', 'muse-state-error', 'menu-valid',
                             'menu-pending', 'menu-size', 'menu-project', 'menu-signature',
                             'menu-mark-error', 'menu-large', 'muse-manual-pending',
                             'muse-current-pending', 'muse-current-rollback'):
                with self.subTest(scenario=scenario):
                    subprocess.run([exe, scenario], check=True)

    def test_partition_split_preserves_every_other_partition(self):
        def table(name):
            return {row.split(',')[0]: row.split(',')[1:] for row in (ROOT / name).read_text().splitlines() if row}
        old, new = table('partitions_hu086.csv'), table('partitions_hu086_nes.csv')
        for name, fields in old.items():
            if name != 'app0' and name != 'model':
                self.assertEqual(new[name], fields, name)
        self.assertNotIn('model', new)
        self.assertEqual(new['app0'], ['app', 'ota_0', '0xb10000', '0x3f0000', ''])
        self.assertEqual(new['nes_menu'], ['app', 'ota_1', '0xf10000', '0x80000', ''])

    def test_health_hook_is_opt_in_and_follows_validation(self):
        app = (ROOT / 'main/app.c').read_text()
        task = app[app.index('static void ota_verify_task(void *arg) {'):]
        task = task[:task.index('#if CONFIG_HOMEHUB_OTA_BOOT')]
        self.assertLess(task.index('esp_ota_mark_app_valid_cancel_rollback()'), task.index('hu086_boot_arm_menu()'))
        self.assertIn('#if CONFIG_MUSE_HU086_NES_LAUNCHER', task)
        self.assertIn('noise_ctrl_is_connected()', task)
        board = (ROOT / 'components/muse/boards/board_hu086.c').read_text()
        self.assertIn('hu086_boot_menu_armed()', board)
        self.assertIn('xTaskCreate(return_to_menu_task, "hu086_menu", 8192', board)
        self.assertIn('xTaskCreate(ota_verify_task, "ota_verify", 8192', app)
        self.assertIn('esp_ota_set_boot_partition(factory)', board)


if __name__ == '__main__':
    unittest.main()
