import ctypes
from pathlib import Path
import runpy
import subprocess
import tempfile
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[1]
PROJECT = ROOT / 'hu086-nes-launcher'
MAIN = PROJECT / 'main'


class Entry(ctypes.Structure):
    _fields_ = [('name', ctypes.c_char * 256)]


class Hu086NesLauncher(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.build = tempfile.TemporaryDirectory()
        library = Path(cls.build.name) / 'rom_files.so'
        subprocess.run([
            'cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-shared', '-fPIC',
            str(MAIN / 'rom_files.c'), '-o', str(library),
        ], check=True, capture_output=True)
        cls.lib = ctypes.CDLL(str(library))
        cls.lib.hu086_rom_filename.argtypes = [ctypes.c_char_p]
        cls.lib.hu086_rom_filename.restype = ctypes.c_bool
        cls.lib.hu086_rom_valid.argtypes = [ctypes.c_char_p]
        cls.lib.hu086_rom_valid.restype = ctypes.c_bool
        cls.lib.hu086_rom_list.argtypes = [ctypes.c_char_p, ctypes.POINTER(Entry), ctypes.c_size_t, ctypes.POINTER(ctypes.c_bool)]
        cls.lib.hu086_rom_list.restype = ctypes.c_int

    @classmethod
    def tearDownClass(cls):
        cls.build.cleanup()

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def rom(self, name='test.nes', flags6=0, flags7=0, truncate=0):
        header = b'NES\x1a' + bytes([1, 1, flags6, flags7]) + bytes(8)
        data = header + bytes((512 if flags6 & 4 else 0) + 16384 + 8192)
        path = self.root / name
        path.write_bytes(data[:-truncate] if truncate else data)
        return str(path).encode()

    def test_nes_extension_is_case_insensitive(self):
        for name in (b'game.nes', b'GAME.NES', b'game.Nes'):
            self.assertTrue(self.lib.hu086_rom_filename(name))

    def test_short_hidden_and_path_names_are_rejected(self):
        for name in (None, b'', b'a', b'.nes', b'.hidden.nes', b'game.nes.zip', b'../game.nes', b'a/game.nes', b'a\\game.nes'):
            with self.subTest(name=name):
                self.assertFalse(self.lib.hu086_rom_filename(name))

    def test_overlong_name_is_rejected(self):
        self.assertFalse(self.lib.hu086_rom_filename(b'a' * 252 + b'.nes'))

    def test_ines_rom_is_accepted(self):
        self.assertTrue(self.lib.hu086_rom_valid(self.rom()))

    def test_ines_trainer_is_accepted(self):
        self.assertTrue(self.lib.hu086_rom_valid(self.rom(flags6=4)))

    def test_truncated_payload_is_rejected(self):
        self.assertFalse(self.lib.hu086_rom_valid(self.rom(truncate=1)))

    def test_nes2_and_unsupported_console_headers_are_rejected(self):
        for flags in (8, 1, 2, 4):
            with self.subTest(flags=flags):
                self.assertFalse(self.lib.hu086_rom_valid(self.rom(flags7=flags)))

    def test_invalid_magic_is_rejected_without_modifying_file(self):
        path = self.root / 'not.nes'
        data = b'not a cartridge' + bytes(24577)
        path.write_bytes(data)
        self.assertFalse(self.lib.hu086_rom_valid(str(path).encode()))
        self.assertEqual(path.read_bytes(), data)

    def test_empty_prg_is_rejected(self):
        path = self.root / 'empty.nes'
        path.write_bytes(b'NES\x1a' + bytes(12))
        self.assertFalse(self.lib.hu086_rom_valid(str(path).encode()))

    def test_size_limit_and_directories_are_rejected(self):
        path = self.root / 'huge.nes'
        with path.open('wb') as file:
            file.write(b'NES\x1a' + bytes([1, 1]) + bytes(10))
            file.truncate(2 * 1024 * 1024 + 1)
        self.assertFalse(self.lib.hu086_rom_valid(str(path).encode()))
        self.assertFalse(self.lib.hu086_rom_valid(str(self.root).encode()))

    def test_listing_filters_and_sorts(self):
        for name in ('Zelda.nes', 'alpha.NES', 'notes.txt', '.hidden.nes'):
            (self.root / name).write_bytes(b'')
        (self.root / 'folder.nes').mkdir()
        entries = (Entry * 8)()
        truncated = ctypes.c_bool()
        count = self.lib.hu086_rom_list(str(self.root).encode(), entries, 8, ctypes.byref(truncated))
        self.assertEqual([entries[i].name for i in range(count)], [b'alpha.NES', b'Zelda.nes'])
        self.assertFalse(truncated.value)

    def test_listing_capacity_is_bounded_and_reported(self):
        for i in range(6):
            (self.root / f'{i}.nes').write_bytes(b'')
        entries = (Entry * 2)()
        truncated = ctypes.c_bool()
        count = self.lib.hu086_rom_list(str(self.root).encode(), entries, 2, ctypes.byref(truncated))
        self.assertEqual(count, 2)
        self.assertTrue(truncated.value)

    def test_missing_directory_is_reported(self):
        entries = (Entry * 1)()
        truncated = ctypes.c_bool()
        self.assertEqual(self.lib.hu086_rom_list(str(self.root / 'missing').encode(), entries, 1, ctypes.byref(truncated)), -1)

    def test_emulator_file_access_is_read_only_and_sd_scoped(self):
        open_file = self.lib.hu086_nes_fopen
        open_file.argtypes = [ctypes.c_char_p, ctypes.c_char_p]
        open_file.restype = ctypes.c_void_p
        canary = self.root / 'existing.sav'
        canary.write_bytes(b'keep this save')
        for path, mode in (
            (b'/sdcard/game.sav', b'wb'), (b'/sdcard/game.sav', b'r+'),
            (b'/sdcard/game.sav', b'a'), (b'/ffat/game.nes', b'rb'),
            (str(canary).encode(), b'wb'), (None, b'rb'), (b'/sdcard/game.nes', None),
        ):
            with self.subTest(path=path, mode=mode):
                self.assertIsNone(open_file(path, mode))
        self.assertEqual(canary.read_bytes(), b'keep this save')
        self.assertIn('COMPILE_DEFINITIONS "fopen=hu086_nes_fopen"', (MAIN / 'CMakeLists.txt').read_text())

    def test_spi_completion_requests_isr_switch_even_when_driver_discards_return(self):
        main = (MAIN / 'main.c').read_text()
        callback = 'static bool transferred(' + main.split('static bool transferred(', 1)[1].split('\nstatic void draw_band(', 1)[0]
        harness = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
typedef int BaseType_t;
typedef void *esp_lcd_panel_io_handle_t;
typedef struct { int unused; } esp_lcd_panel_io_event_data_t;
#define pdFALSE 0
#define pdTRUE 1
static void *dma_done = (void *)0x42;
static BaseType_t requested_wake;
static unsigned signals, switches;
static void xSemaphoreGiveFromISR(void *semaphore, BaseType_t *wake) {
    assert(semaphore == dma_done && *wake == pdFALSE);
    signals++;
    *wake = requested_wake;
}
void request_switch(void) { assert(signals > switches && requested_wake == pdTRUE); switches++; }
#define portYIELD_FROM_ISR() request_switch()
''' + callback + r'''
static void sdk_spi_post_callback(void) { transferred(NULL, NULL, NULL); }
int main(void) {
    requested_wake = pdFALSE;
    assert(!transferred(NULL, NULL, NULL));
    assert(signals == 1 && switches == 0);
    requested_wake = pdTRUE;
    sdk_spi_post_callback();
    assert(signals == 2 && switches == 1);
    assert(transferred(NULL, NULL, NULL));
    assert(signals == 3 && switches == 2);
    requested_wake = pdFALSE;
    sdk_spi_post_callback();
    assert(signals == 4 && switches == 2);
    return 0;
}
'''
        executable = self.root / 'spi_completion'
        subprocess.run(['cc', '-std=c11', '-Wall', '-Werror', '-x', 'c', '-', '-o', str(executable)],
                       input=harness, text=True, check=True, capture_output=True)
        result = subprocess.run([str(executable)], cwd=self.root, capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_emulation_preempts_idle_and_transfers_complete_frames_in_fifteen_bands(self):
        port = (MAIN / 'osd_port.c').read_text()
        run = 'void hu086_nes_run(' + port.split('void hu086_nes_run(', 1)[1]
        main = (MAIN / 'main.c').read_text()
        self.assertIn('enum { LCD_BAND_ROWS = 16 };', main)
        self.assertIn('band = heap_caps_malloc(320 * LCD_BAND_ROWS * sizeof(*band), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)', main)
        self.assertIn('.max_transfer_sz = 320 * LCD_BAND_ROWS * 2', main)
        frame = 'void hu086_nes_frame(' + main.split('void hu086_nes_frame(', 1)[1].split('\nunsigned hu086_buttons', 1)[0]
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#define ESP_LOGI(tag, ...) ((void)(tag), (void)printf(__VA_ARGS__))
#define tskIDLE_PRIORITY 0
#define LCD_BAND_ROWS 16
typedef unsigned UBaseType_t;
static UBaseType_t priority = 3;
static unsigned runs, shutdowns, bands;
static uint16_t band[320 * LCD_BAND_ROWS];
static uint8_t pixels[240][256];
static uint16_t colors[256];
static UBaseType_t uxTaskPriorityGet(void *task) { assert(!task); return priority; }
static void vTaskPrioritySet(void *task, UBaseType_t value) { assert(!task); priority = value; }
static int nofrendo_main(int argc, char **argv) {
    assert(argc == 1 && !strcmp(argv[0], "/sdcard/game.nes"));
    assert(priority == tskIDLE_PRIORITY + 1 && priority < 4);
    runs++;
    return 0;
}
static void osd_shutdown(void) { assert(priority == 1); shutdowns++; }
static int64_t esp_timer_get_time(void) { static int64_t now; return ++now * 1000; }
static void draw_band(int x, int y, int width, int height) {
    assert(x == 32 && y == (int)bands * 16 && width == 256 && height == 16);
    for (int dy = 0; dy < height; dy++)
        for (int px = 0; px < width; px++) assert(band[dy * width + px] == colors[pixels[y + dy][px]]);
    bands++;
}
''' + run + frame + r'''
int main(int argc, char **argv) {
    assert(argc == 2);
    if (!strcmp(argv[1], "priority")) {
        hu086_nes_run("/sdcard/game.nes");
        assert(priority == 3 && runs == 1 && shutdowns == 1);
        return 0;
    }
    const uint8_t *lines[240];
    for (int i = 0; i < 256; i++) colors[i] = (uint16_t)(0x4100 + i);
    for (int y = 0; y < 240; y++) {
        lines[y] = pixels[y];
        for (int x = 0; x < 256; x++) pixels[y][x] = (uint8_t)(y * 3 + x);
    }
    hu086_nes_frame(lines, colors);
    assert(bands == 15);
    return 0;
}
'''
        executable = self.root / 'frame_scheduling'
        subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-x', 'c', '-', '-o', str(executable)],
                       input=harness, text=True, check=True, capture_output=True)
        for scenario in ('priority', 'pixels'):
            with self.subTest(scenario=scenario):
                result = subprocess.run([str(executable), scenario], cwd=self.root, capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_emulation_yield_bounds_idle_starvation_without_sleeping_every_frame(self):
        port = (MAIN / 'osd_port.c').read_text()
        function = 'static void emulation_yield(' + port.split('static void emulation_yield(', 1)[1].split('\nvoid *mem_alloc', 1)[0]
        self.assertIn('last_idle_tick = xTaskGetTickCount();', port.split('int osd_init(void)', 1)[1])
        harness = r'''
#include <assert.h>
#include <stdint.h>
typedef uint32_t TickType_t;
#define pdMS_TO_TICKS(value) ((value) / 10)
static TickType_t now, last_idle_tick;
static unsigned sleeps;
static TickType_t xTaskGetTickCount(void) { return now; }
static void vTaskDelay(TickType_t ticks) { assert(ticks == 1); now += ticks; sleeps++; }
''' + function + r'''
int main(void) {
    last_idle_tick = now = 100;
    for (int i = 0; i < 120; i++) emulation_yield();
    assert(sleeps == 0);
    now = 101;
    emulation_yield();
    assert(sleeps == 0);
    now = 102;
    emulation_yield();
    assert(sleeps == 1 && now == 103 && last_idle_tick == 103);
    now = 104;
    emulation_yield();
    assert(sleeps == 1);
    now = 105;
    emulation_yield();
    assert(sleeps == 2 && last_idle_tick == 106);
    last_idle_tick = now = UINT32_MAX - 1;
    emulation_yield();
    now = UINT32_MAX;
    emulation_yield();
    assert(sleeps == 2);
    now = 0;
    emulation_yield();
    assert(sleeps == 3 && now == 1 && last_idle_tick == 1);
    for (int i = 0; i < 120; i++) emulation_yield();
    assert(sleeps == 3);
    return 0;
}
'''
        executable = self.root / 'idle_budget'
        subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-x', 'c', '-', '-o', str(executable)],
                       input=harness, text=True, check=True, capture_output=True)
        subprocess.run([str(executable)], cwd=self.root, check=True, capture_output=True)

    def test_prepared_core_preserves_ppu_fences_and_polls_input_on_skipped_frames(self):
        port = (MAIN / 'osd_port.c').read_text()
        input_handler = port.split('void osd_getinput(void)', 1)[1].split('void osd_getmouse', 1)[0]
        self.assertIn('emulation_yield();', input_handler)
        self.assertNotIn('vTaskDelay(', input_handler)
        video = '''int vid_setmode(int width, int height)
{
   if (primary_buffer) bmp_destroy(&primary_buffer);
   primary_buffer = bmp_create(width, height, 0);
   if (!primary_buffer) return -1;
   bmp_clear(primary_buffer, GUI_BLACK);
   return 0;
}
static int vid_findmode
'''
        machine = '''static void system_video(bool draw)
{
   if (false == draw)
   {
      gui_frame(false);
      return;
   }
   gui_frame(true);
   vid_flush();
   osd_getinput();
}
static void mem_trash
'''
        files = {
            'COPYING.LGPL': '',
            'src/pcx.h': 'typedef struct pcxheader_s { char bytes[128]; } pcxheader_t;',
            'src/libsnss/libsnss.c': 'strncpy(&headerBytes[0], header->tag, TAG_LENGTH);',
            'src/nes/nes_rom.c': '\n'.join(f'strncpy({destination}, {origin}, PATH_MAX);' for destination, origin in (
                ('fn', 'rominfo->filename'), ('filename', 'rominfo->filename'),
                ('romname', 'rominfo->filename'), ('romname', 'strrchr(rominfo->filename, PATH_SEP) + 1'))),
            'src/nes/nesstate.c': 'strncpy(fn, machine->rominfo->filename, PATH_MAX - 4);\n' * 2,
            'src/nes/nes_ppu.c': '\n'.join(f'      ppu.page[page_num++] = location;\n   case {case}:' for case in (4, 2, 1)),
            'src/vid_drv.c': video + '\n'.join(f'         case {case}:' for case in range(7, 0, -1)),
            'src/nes/nes.c': machine,
        }
        upstream, output = self.root / 'upstream', self.root / 'prepared'
        for name, text in files.items():
            path = upstream / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text)
        prepare = runpy.run_path(str(PROJECT / 'prepare_nofrendo.py'))['prepare']
        with patch('subprocess.check_output', side_effect=['f3df891e3099fb443c7d1de8a36fb1a0d24f880e', '']):
            prepare(upstream, output)
        video = (output / 'vid_drv.c').read_text().split('static int vid_findmode', 1)[0]
        machine = (output / 'nes/nes.c').read_text().split('static void mem_trash', 1)[0]
        harness = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define GUI_BLACK 0
#define FENCE 32
typedef struct {
    int width, height, pitch;
    size_t bytes;
    uint8_t *storage, *data, *line[240];
} bitmap_t;
static bitmap_t *primary_buffer;
static unsigned polls, draws, skips, flushes;
static bitmap_t *bmp_create(int width, int height, int overdraw) {
    assert(width == 256 && height == 240);
    bitmap_t *bitmap = calloc(1, sizeof(*bitmap));
    assert(bitmap);
    bitmap->width = width;
    bitmap->height = height;
    bitmap->pitch = width + 2 * overdraw;
    bitmap->bytes = bitmap->pitch * height;
    bitmap->storage = malloc(bitmap->bytes + 2 * FENCE);
    assert(bitmap->storage);
    memset(bitmap->storage, 0xa5, bitmap->bytes + 2 * FENCE);
    bitmap->data = bitmap->storage + FENCE;
    for (int y = 0; y < height; y++) bitmap->line[y] = bitmap->data + overdraw + y * bitmap->pitch;
    return bitmap;
}
static void bmp_destroy(bitmap_t **bitmap) {
    free((*bitmap)->storage);
    free(*bitmap);
    *bitmap = NULL;
}
static void bmp_clear(bitmap_t *bitmap, uint8_t color) { memset(bitmap->data, color, bitmap->bytes); }
static void gui_frame(bool draw) { if (draw) draws++; else skips++; }
static void vid_flush(void) { flushes++; }
static void osd_getinput(void) { polls++; }
''' + video + machine + r'''
int main(int argc, char **argv) {
    assert(argc == 2);
    if (!strcmp(argv[1], "input")) {
        for (int i = 0; i < 120; i++) system_video(false);
        assert(polls == 120 && skips == 120 && flushes == 0);
        system_video(true);
        assert(polls == 121 && draws == 1 && flushes == 1);
        return 0;
    }
    for (int scroll = 0; scroll < 8; scroll++) {
        assert(vid_setmode(256, 240) == 0);
        for (int y = 0; y < 240; y++) {
            memset(primary_buffer->line[y] - scroll, 0x33, 33 * 8);
            memset(primary_buffer->line[y] + 255, 0x77, 8);
        }
        for (int i = 0; i < FENCE; i++) {
            assert(primary_buffer->storage[i] == 0xa5);
            assert(primary_buffer->data[primary_buffer->bytes + i] == 0xa5);
        }
    }
    bmp_destroy(&primary_buffer);
    return 0;
}
'''
        executable = self.root / 'ppu_fences'
        subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-x', 'c', '-', '-o', str(executable)],
                       input=harness, text=True, check=True, capture_output=True)
        for scenario in ('fences', 'input'):
            with self.subTest(scenario=scenario):
                result = subprocess.run([str(executable), scenario], cwd=self.root, capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_video_surface_exists_before_core_framebuffer_and_owns_its_storage(self):
        source = (MAIN / 'osd_port.c').read_text()
        video = 'static int video_init(' + source.split('static int video_init(', 1)[1].split('\nvoid osd_getinput(', 1)[0]
        state = '\n'.join(line for line in source.splitlines() if line.startswith('static bitmap_t *video_surface;'))
        harness = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t uint8;
typedef struct { uint8 r, g, b; } rgb_t;
typedef struct { int x, y, width, height; } rect_t;
typedef struct { int width, height; uint8 *line[240]; uint8 data[256 * 240]; } bitmap_t;
typedef struct {
    const char *name;
    int (*init)(int, int);
    void (*shutdown)(void);
    int (*set_mode)(int, int);
    void (*set_palette)(rgb_t *);
    void (*clear)(uint8);
    bitmap_t *(*lock_write)(void);
    void (*free_write)(int, rect_t *);
    void (*custom_blit)(bitmap_t *, int, rect_t *);
    bool invalidate;
} viddriver_t;
typedef struct { int default_width, default_height; viddriver_t *driver; } vidinfo_t;
static bitmap_t *primary;
static uint16_t palette[256];
static bool fail_allocation;
static unsigned created, destroyed, frames;
typedef uint32_t TickType_t;
static TickType_t last_idle_tick;
static TickType_t xTaskGetTickCount(void) { return 4242; }
bitmap_t *vid_getbuffer(void) { return primary; }
bitmap_t *bmp_create(int width, int height, int overdraw) {
    assert(width == 256 && height == 240 && overdraw == 0);
    if (fail_allocation) return NULL;
    bitmap_t *result = calloc(1, sizeof(*result));
    assert(result);
    result->width = width;
    result->height = height;
    for (int y = 0; y < height; y++) result->line[y] = result->data + y * width;
    created++;
    return result;
}
void bmp_destroy(bitmap_t **bitmap) {
    assert(bitmap && *bitmap);
    free(*bitmap);
    *bitmap = NULL;
    destroyed++;
}
void bmp_clear(bitmap_t *bitmap, uint8 color) {
    assert(bitmap);
    memset(bitmap->data, color, sizeof(bitmap->data));
}
static void hu086_nes_frame(const uint8_t *const *lines, const uint16_t *colors) {
    assert(lines && colors);
    frames++;
}
''' + state + '\n' + video + r'''
int main(int argc, char **argv) {
    assert(argc == 2);
    vidinfo_t info;
    osd_getvideoinfo(&info);
    assert(!vid_getbuffer());
    assert(info.driver->init(320, 240) != 0 && created == 0);
    if (!strcmp(argv[1], "oom")) {
        fail_allocation = true;
        assert(info.driver->init(256, 240) != 0);
        assert(info.driver->lock_write() == NULL);
        info.driver->shutdown();
        assert(created == 0 && destroyed == 0);
        return 0;
    }
    assert(info.driver->init(256, 240) == 0);
    bitmap_t *surface = info.driver->lock_write();
    assert(surface && surface->width == 256 && surface->height == 240);
    assert(created == 1);
    info.driver->clear(7);
    assert(surface->data[0] == 7);
    info.driver->free_write(-1, NULL);
    assert(info.driver->set_mode(256, 240) == 0 && created == 1);
    primary = bmp_create(256, 240, 0);
    bmp_clear(primary, 0x55);
    assert(info.driver->lock_write() == surface && surface != primary);
    info.driver->clear(0);
    assert(surface->data[0] == 0 && primary->data[0] == 0x55);
    info.driver->custom_blit(primary, -1, NULL);
    assert(frames == 1 && last_idle_tick == 4242);
    bmp_destroy(&primary);
    info.driver->shutdown();
    assert(info.driver->lock_write() == NULL && created == destroyed);
    info.driver->shutdown();
    assert(created == destroyed);
    return 0;
}
'''
        executable = self.root / 'video_surface'
        subprocess.run(['cc', '-std=c11', '-Wall', '-Werror', '-x', 'c', '-', '-o', str(executable)],
                       input=harness, text=True, check=True, capture_output=True)
        for scenario in ('ready', 'oom'):
            with self.subTest(scenario=scenario):
                result = subprocess.run([str(executable), scenario], cwd=self.root, capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_next_press_preserves_button_edges_and_combined_inputs(self):
        source = (MAIN / 'main.c').read_text()
        function = 'static unsigned next_press(void)\n' + source.split(
            'static unsigned next_press(void)\n', 1)[1].split('\nstatic void ', 1)[0]
        harness = r'''
#include <assert.h>
#define pdMS_TO_TICKS(value) (value)
static const unsigned states[] = {0, 64, 64, 64, 0, 0, 64, 0, 32, 0, 16, 0, 128, 0, 80};
static unsigned position;
static unsigned hu086_buttons(void) {
    assert(position < sizeof(states) / sizeof(*states));
    return states[position++];
}
static void hu086_power_poll(void) {}
static void vTaskDelay(int ticks) { assert(ticks == 10); }
''' + function + r'''
int main(void) {
    const unsigned expected[] = {64, 64, 32, 16, 128, 80};
    for (unsigned i = 0; i < sizeof(expected) / sizeof(*expected); i++)
        assert(next_press() == expected[i]);
    return 0;
}
'''
        executable = self.root / 'button_edges'
        subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-x', 'c', '-', '-o', str(executable)],
                       input=harness, text=True, check=True, capture_output=True)
        subprocess.run([str(executable)], check=True, capture_output=True)

    def test_rom_selection_has_input_cancel_reject_and_launch_diagnostics(self):
        source = (MAIN / 'main.c').read_text()
        selection = source.split('static void select_rom(void)', 1)[1].split('static void start_muse(void)', 1)[0]
        for diagnostic in ('log_press("ROM", press)', 'ROM selection cancelled', 'ROM validation rejected', 'ROM launch:'):
            with self.subTest(diagnostic=diagnostic):
                self.assertIn(diagnostic, selection)
        self.assertIn('log_press("MENU", press)', source)
        self.assertIn('GPIO45/48/47/21=', source)

    def test_mount_never_formats_or_uses_stock_filesystems(self):
        source = (MAIN / 'main.c').read_text()
        self.assertIn('.format_if_mount_failed = false', source)
        self.assertIn('slot.width = 1', source)
        for pin in ('slot.clk = 10', 'slot.cmd = 9', 'slot.d0 = 11'):
            self.assertIn(pin, source)
        for forbidden in ('nvs_flash_erase', 'esp_partition_erase_range', '"/ffat"', '"/model"'):
            self.assertNotIn(forbidden, source)

    def test_signature_checks_and_rollback_are_enabled(self):
        config = (PROJECT / 'sdkconfig.defaults').read_text()
        for name in ('SECURE_SIGNED_APPS_NO_SECURE_BOOT', 'SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT', 'SECURE_BOOT_BUILD_SIGNED_BINARIES', 'BOOTLOADER_APP_ROLLBACK_ENABLE'):
            self.assertIn(f'CONFIG_{name}=y', config)
        self.assertIn('hu086_boot_select_muse()', (MAIN / 'main.c').read_text())
        self.assertIn('esp_ota_set_boot_partition(target)', (ROOT / 'components/hu086_boot/hu086_boot.c').read_text())

    def test_offline_project_blocks_flash_targets(self):
        source = (PROJECT / 'CMakeLists.txt').read_text()
        self.assertIn('flash app-flash bootloader-flash partition-table-flash erase-flash', source)
        self.assertIn('add_dependencies(${target} hu086_refuse_flash)', source)


if __name__ == '__main__':
    unittest.main()
