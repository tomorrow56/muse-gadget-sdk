from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
BOARD = ROOT / 'components/muse/boards/board_hu086.c'


class Hu086Board(unittest.TestCase):
    def test_button_edges_and_hold_thresholds(self):
        source = BOARD.read_text()
        start = source.index('static unsigned poll_buttons(void)')
        poll = source[start:source.index('static esp_err_t power_off(void)', start)]
        code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#define MUSE_BTN_TALK_PRESS (1u << 0)
#define MUSE_BTN_TALK_RELEASE (1u << 1)
#define MUSE_BTN_AUX_PRESS (1u << 2)
#define MUSE_BTN_AUX_RELEASE (1u << 3)
#define MUSE_BTN_UP (1u << 4)
#define MUSE_BTN_LEFT (1u << 6)
#define MUSE_BTN_RIGHT (1u << 7)
#define MUSE_BTN_DOWN (1u << 5)
#define MUSE_BTN_ENTER (1u << 8)
#define MUSE_BTN_ESCAPE (1u << 9)
#define MUSE_BTN_POWER_PRESS (1u << 10)
#define MUSE_BTN_POWER_RELEASE (1u << 11)
#define MUSE_BTN_POWER_LONG (1u << 12)
typedef struct { bool pressed; unsigned edge; } muse_gpio_button_t;
static muse_gpio_button_t s_keys[8], s_power;
static int64_t s_return_since, s_power_since, now;
static bool s_return_attempted, s_power_long;
static unsigned returns;
static unsigned muse_gpio_button_poll(muse_gpio_button_t *key) {
    unsigned edge = key->edge;
    key->edge = 0;
    return edge;
}
static unsigned muse_input_press_seen_for(unsigned ev) { return ev; }
static int64_t esp_timer_get_time(void) { return now; }
static void return_to_factory(void) { returns++; }
'''
        events = source[source.index('static const unsigned s_key_events[]'):]
        code += events[:events.index('};') + 2] + '\n' + poll
        code += r'''
int main(void) {
    now = 100;
    for (size_t i = 0; i < 8; i++) {
        s_keys[i].edge = MUSE_BTN_TALK_PRESS;
        assert(poll_buttons() == s_key_events[i]);
        s_keys[i].edge = MUSE_BTN_TALK_RELEASE;
        unsigned want = i == 4 ? MUSE_BTN_AUX_RELEASE : i == 6 ? MUSE_BTN_TALK_RELEASE : 0;
        assert(poll_buttons() == want);
    }
    s_power.pressed = true;
    s_power.edge = MUSE_BTN_TALK_PRESS;
    assert(poll_buttons() == MUSE_BTN_POWER_PRESS);
    now += 1499999;
    assert(poll_buttons() == 0);
    now++;
    assert(poll_buttons() == MUSE_BTN_POWER_LONG);
    assert(poll_buttons() == 0);
    s_power.pressed = false;
    s_power.edge = MUSE_BTN_TALK_RELEASE;
    assert(poll_buttons() == MUSE_BTN_POWER_RELEASE);
    s_keys[5].pressed = true;
    poll_buttons();
    now += 3000000;
    poll_buttons();
    assert(returns == 0);
    s_keys[7].pressed = true;
    poll_buttons();
    now += 1999999;
    poll_buttons();
    assert(returns == 0);
    now++;
    poll_buttons();
    assert(returns == 1);
    poll_buttons();
    assert(returns == 1);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            exe = str(Path(tmp) / 'buttons')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-x', 'c', '-', '-o', exe],
                           input=code, text=True, check=True)
            subprocess.run([exe], check=True)

    def test_google_tts_reply_configuration(self):
        overlay = (ROOT / 'devices/sdkconfig.muse-hu086').read_text()
        for setting in ('CONFIG_MUSE_GOOGLE_TTS=y', 'CONFIG_MUSE_GOOGLE_TTS_LANGUAGE="ja-JP"',
                        'CONFIG_MUSE_GOOGLE_TTS_VOICE="ja-JP-Wavenet-B"'):
            self.assertTrue(setting in overlay.splitlines(), 'HU-086 Japanese reply TTS configuration missing')
        self.assertFalse('CONFIG_MUSE_GOOGLE_TTS_API_KEY=' in overlay, 'TTS keys must remain outside tracked profiles')

    def test_lcd_uses_measured_panel_polarity(self):
        self.assertTrue('esp_lcd_panel_invert_color(s_panel, true)' in BOARD.read_text(),
                        'HU-086 panel must enable inversion to avoid the reported negative image')

    def test_flat_keyboard_footer_has_disjoint_text_bounds(self):
        source = (ROOT / 'components/muse/muse_menu.c').read_text()
        functions = ''
        for name in ('static int bar_slot(', 'static void align_on_bar('):
            start = source.index(name)
            functions += source[start:source.index('\n}\n', start) + 3]
        start = source.index('    lv_obj_t *rule = lv_obj_create(s_root);')
        footer = source[start:source.index('\n}\n', start)]
        code = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
enum { LV_ALIGN_BOTTOM_LEFT, LV_ALIGN_LEFT_MID, LV_ALIGN_BOTTOM_MID, LV_ALIGN_TOP_MID,
       LV_ALIGN_BOTTOM_RIGHT, LV_ALIGN_RIGHT_MID, LV_ALIGN_TOP_RIGHT, LV_ALIGN_CENTER };
enum { LV_OPA_COVER, LV_TEXT_ALIGN_LEFT, LV_TEXT_ALIGN_RIGHT, LV_LABEL_LONG_MODE_WRAP };
#define COLOR_RULE 1
#define COLOR_TEXT 2
#define LV_SYMBOL_RIGHT ">"
#define LV_SYMBOL_DOWN "v"
typedef struct { int align, x, y; } muse_button_hint_t;
typedef struct { int char_width; } lv_font_t;
typedef struct { int align, x, width, text_align; const char *text; const lv_font_t *font; } lv_obj_t;
static struct { bool keyboard; } board, *muse_board = &board;
static lv_obj_t objects[4], root, *s_root = &root, *s_hint_down, *s_hint_select;
static int count;
static const char *s_down_text;
static lv_obj_t *lv_obj_create(lv_obj_t *parent) {
    lv_obj_t *o = &objects[count++]; memset(o, 0, sizeof(*o)); o->width = -1; return o;
}
static void lv_obj_remove_style_all(lv_obj_t *o) {}
static void lv_obj_set_size(lv_obj_t *o, int w, int h) { o->width = w; }
static void lv_obj_set_width(lv_obj_t *o, int w) { o->width = w; }
static int lv_color_hex(int c) { return c; }
static int lv_pct(int p) { return p; }
static void muse_theme_set_style_bg_color(lv_obj_t *o, int c, int part) {}
static void lv_obj_set_style_bg_opa(lv_obj_t *o, int c, int part) {}
static void lv_obj_set_style_transform_rotation(lv_obj_t *o, int value, int part) {}
static void lv_obj_set_style_transform_pivot_x(lv_obj_t *o, int value, int part) {}
static void lv_obj_set_style_transform_pivot_y(lv_obj_t *o, int value, int part) {}
static void lv_obj_set_style_text_align(lv_obj_t *o, int align, int part) { o->text_align = align; }
static void lv_label_set_long_mode(lv_obj_t *o, int mode) { assert(mode == LV_LABEL_LONG_MODE_WRAP); }
static void lv_obj_align(lv_obj_t *o, int align, int x, int y) { o->align = align; o->x = x; }
static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, int color, const char *text) {
    lv_obj_t *o = lv_obj_create(parent); o->font = font; o->text = text; return o;
}
''' + functions + r'''
static void build_footer(bool flat, bool keyboard) {
    int w = 320, pad = 8, hint_h = 44, strip = 0;
    bool small = false, aux_side = false;
    bool split_hints = flat && keyboard && !small;
    static const lv_font_t normal = {10}, compact = {7};
    const lv_font_t *font = &normal, *hint_font = split_hints ? &compact : font;
    static const muse_button_hint_t talk_icon = {LV_ALIGN_BOTTOM_RIGHT, -6, -6};
    static const muse_button_hint_t aux_icon = {LV_ALIGN_TOP_RIGHT, -6, 6};
    const muse_button_hint_t *talk = &talk_icon, *aux = &aux_icon;
    (void)hint_font; (void)split_hints;
    board.keyboard = keyboard; count = 0;
''' + footer + r'''
}
static int width(lv_obj_t *o) { return o->width >= 0 ? o->width : (int)strlen(o->text) * o->font->char_width; }
static int left(lv_obj_t *o) {
    return o->align == LV_ALIGN_BOTTOM_LEFT ? o->x :
           o->align == LV_ALIGN_BOTTOM_MID ? (320 - width(o)) / 2 + o->x : 320 - width(o) + o->x;
}
int main(void) {
    const char *back[] = {"Esc Back", "Esc Cancel", "Back"};
    const char *select[] = {"Enter Toggle", "Enter Power off", "Enter Change"};
    for (size_t i = 0; i < 3; i++) {
        build_footer(true, true);
        s_hint_down->text = back[i]; s_hint_select->text = select[i];
        assert(left(s_hint_down) >= 0 && left(s_hint_select) + width(s_hint_select) <= 320);
        assert(left(s_hint_down) + width(s_hint_down) + 8 <= left(s_hint_select));
        assert(s_hint_down->width > 0 && s_hint_select->width > 0);
        assert(s_hint_down->text_align == LV_TEXT_ALIGN_LEFT && s_hint_select->text_align == LV_TEXT_ALIGN_RIGHT);
    }
    build_footer(false, true);
    assert(s_hint_down->align == LV_ALIGN_BOTTOM_MID && s_hint_select->align == LV_ALIGN_BOTTOM_RIGHT);
    assert(s_hint_down->width == -1 && s_hint_select->width == -1);
    build_footer(true, false);
    assert(s_hint_down->align == LV_ALIGN_BOTTOM_MID && s_hint_select->align == LV_ALIGN_BOTTOM_RIGHT);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            exe = str(Path(tmp) / 'footer')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                            '-Wno-unused-function', '-x', 'c', '-', '-o', exe], input=code, text=True, check=True)
            result = subprocess.run([exe], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_bridge_requires_explicit_command_port(self):
        import importlib.util
        from types import SimpleNamespace
        spec = importlib.util.spec_from_file_location('hu086_ports', ROOT / 'tools/muse/ports.py')
        ports = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(ports)
        bridge = SimpleNamespace(device='/dev/ttyUSB0', vid=0x1a86, pid=0x7523, serial_number=None)
        self.assertEqual(ports.find('hu086', ports=[bridge]), bridge.device)
        self.assertNotIn(bridge.device, ports.command_ports(ports=[bridge]))

    def test_overlay_preserves_apps_and_uart_console(self):
        overlay = (ROOT / 'devices/sdkconfig.muse-hu086').read_text()
        for setting in ('CONFIG_HOMEHUB_OTA_ENABLED=n',
                        'CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions_hu086.csv"',
                        'CONFIG_ESP_CONSOLE_UART_DEFAULT=y', 'CONFIG_MUSE_VOICE_NOTE_TOGGLE=y'):
            self.assertIn(setting, overlay.splitlines())
        script = str(ROOT / 'tools/muse/board.sh')
        for command in ('flash', 'flash-monitor', 'typo'):
            with self.subTest(command=command):
                result = subprocess.run(['bash', script, command, 'hu086'], capture_output=True, text=True)
                self.assertEqual(result.returncode, 2)
                self.assertIn('full flashing is disabled', result.stderr)


if __name__ == '__main__':
    unittest.main()
