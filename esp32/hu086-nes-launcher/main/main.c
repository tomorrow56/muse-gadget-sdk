#include "platform.h"
#include "rom_files.h"
#include "hu086_boot.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "driver/sdmmc_host.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "noftypes.h"
#include "gui_elem.h"

enum { LCD_BAND_ROWS = 16 };
static const int pins[] = {18, 8, 46, 14, 45, 48, 47, 21};
static esp_lcd_panel_handle_t panel;
static SemaphoreHandle_t dma_done;
static uint16_t *band, *screen;
static i2s_chan_handle_t speaker;
static sdmmc_card_t *card;
static hu086_rom_entry_t entries[96];

static uint16_t wire_color(uint16_t color)
{
    return __builtin_bswap16(color);
}

static bool transferred(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *event, void *context)
{
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR(dma_done, &wake);
    if (wake == pdTRUE) portYIELD_FROM_ISR();
    return wake == pdTRUE;
}

static void draw_band(int x, int y, int width, int height)
{
    ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(panel, x, y, x + width, y + height, band));
    ESP_ERROR_CHECK(xSemaphoreTake(dma_done, pdMS_TO_TICKS(1000)) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT);
}

void hu086_display_init(void)
{
    ESP_ERROR_CHECK(gpio_set_level(1, 1));
    ESP_ERROR_CHECK(gpio_set_direction(1, GPIO_MODE_OUTPUT));
    ESP_ERROR_CHECK(gpio_set_level(17, 0));
    ESP_ERROR_CHECK(gpio_set_direction(17, GPIO_MODE_OUTPUT));
    ESP_ERROR_CHECK(gpio_set_level(42, 1));
    ESP_ERROR_CHECK(gpio_set_direction(42, GPIO_MODE_OUTPUT));
    for (size_t i = 0; i < sizeof(pins) / sizeof(*pins); i++) {
        ESP_ERROR_CHECK(gpio_set_direction(pins[i], GPIO_MODE_INPUT));
        ESP_ERROR_CHECK(gpio_set_pull_mode(pins[i], GPIO_PULLUP_ONLY));
    }
    ESP_ERROR_CHECK(gpio_set_direction(2, GPIO_MODE_INPUT));
    ESP_ERROR_CHECK(gpio_set_pull_mode(2, GPIO_PULLUP_ONLY));
    dma_done = xSemaphoreCreateBinary();
    band = heap_caps_malloc(320 * LCD_BAND_ROWS * sizeof(*band), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    screen = heap_caps_malloc(320 * 240 * sizeof(*screen), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_ERROR_CHECK(dma_done && band && screen ? ESP_OK : ESP_ERR_NO_MEM);
    spi_bus_config_t bus = {
        .mosi_io_num = 39, .miso_io_num = -1, .sclk_io_num = 40,
        .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = 320 * LCD_BAND_ROWS * 2,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_CH_AUTO));
    esp_lcd_panel_io_handle_t io;
    esp_lcd_panel_io_spi_config_t config = {
        .cs_gpio_num = -1, .dc_gpio_num = 38, .spi_mode = 3, .pclk_hz = 40000000,
        .trans_queue_depth = 2, .lcd_cmd_bits = 8, .lcd_param_bits = 8,
        .on_color_trans_done = transferred,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &config, &io));
    esp_lcd_panel_dev_config_t device = {
        .reset_gpio_num = 41, .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB, .bits_per_pixel = 16,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(io, &device, &panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel, true));
    ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(panel, true));
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel, true, false));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));
    ESP_ERROR_CHECK(gpio_set_level(42, 0));
}

static void text_at(int x, int y, const char *text, int scale, uint16_t color)
{
    for (; *text && x + 6 * scale <= 320; text++, x += 6 * scale) {
        unsigned character = (unsigned char)*text;
        if (character < 32 || character > 127) character = '?';
        const fontchar_t *glyph = &small.character[character - 32];
        for (int row = 0; row < small.height; row++) {
            for (int column = 0; column < 6; column++) {
                if (!(glyph->lines[row] & (0x80 >> column))) continue;
                for (int dy = 0; dy < scale; dy++) {
                    for (int dx = 0; dx < scale; dx++) {
                        int px = x + column * scale + dx, py = y + row * scale + dy;
                        if (px >= 0 && py >= 0 && px < 320 && py < 240) screen[py * 320 + px] = wire_color(color);
                    }
                }
            }
        }
    }
}

void hu086_text_screen(const char *title, const char *const *rows, size_t count, size_t selected)
{
    memset(screen, 0, 320 * 240 * sizeof(*screen));
    text_at(10, 10, title, 2, 0x07ff);
    size_t first = selected / 9 * 9;
    for (size_t i = first; i < count && i < first + 9; i++) {
        text_at(10, 40 + (int)(i - first) * 20, i == selected ? ">" : " ", 2, 0xffe0);
        text_at(25, 40 + (int)(i - first) * 20, rows[i], 2, i == selected ? 0xffe0 : 0xffff);
    }
    if (count) text_at(10, 228, "A/START:Select  B/SELECT:Back", 1, 0xffff);
    for (int y = 0; y < 240; y += LCD_BAND_ROWS) {
        memcpy(band, screen + y * 320, 320 * LCD_BAND_ROWS * sizeof(*band));
        draw_band(0, y, 320, LCD_BAND_ROWS);
    }
}

void hu086_nes_frame(const uint8_t *const *lines, const uint16_t *palette)
{
    static unsigned frames;
    static int64_t since, draw_us, rgb_us, lcd_us;
    int64_t started = esp_timer_get_time();
    if (!since) since = started;
    for (int y = 0; y < 240; y += LCD_BAND_ROWS) {
        int64_t band_started = esp_timer_get_time();
        for (int dy = 0; dy < LCD_BAND_ROWS; dy++) {
            for (int x = 0; x < 256; x++) band[dy * 256 + x] = palette[lines[y + dy][x]];
        }
        int64_t converted = esp_timer_get_time();
        draw_band(32, y, 256, LCD_BAND_ROWS);
        rgb_us += converted - band_started;
        lcd_us += esp_timer_get_time() - converted;
    }
    int64_t now = esp_timer_get_time();
    draw_us += now - started;
    frames++;
    if (now - since >= 2000000) {
        ESP_LOGI("hu086.nes", "NES video: %u frames in %u ms, draw avg=%u us, rgb avg=%u us, lcd avg=%u us", frames,
                 (unsigned)((now - since) / 1000), (unsigned)(draw_us / frames),
                 (unsigned)(rgb_us / frames), (unsigned)(lcd_us / frames));
        since = now;
        frames = 0;
        draw_us = 0;
        rgb_us = 0;
        lcd_us = 0;
    }
}

unsigned hu086_buttons(void)
{
    static unsigned candidate, stable;
    static int64_t since;
    unsigned raw = 0;
    for (unsigned i = 0; i < sizeof(pins) / sizeof(*pins); i++) {
        if (!gpio_get_level(pins[i])) raw |= 1u << i;
    }
    int64_t now = esp_timer_get_time();
    if (raw != candidate) {
        candidate = raw;
        since = now;
    }
    if (now - since >= 25000) stable = candidate;
    return stable;
}

void hu086_power_poll(void)
{
    static int64_t since;
    if (gpio_get_level(2)) {
        since = 0;
        return;
    }
    if (!since) since = esp_timer_get_time();
    if (esp_timer_get_time() - since < 1500000) return;
    gpio_set_level(17, 0);
    gpio_set_level(42, 1);
    while (!gpio_get_level(2)) vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(1, 0);
    for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
}

void hu086_audio_init(void)
{
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    channel.auto_clear = true;
    ESP_ERROR_CHECK(i2s_new_channel(&channel, &speaker, NULL));
    i2s_std_config_t config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(32000),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {.mclk = I2S_GPIO_UNUSED, .bclk = 15, .ws = 16, .dout = 7, .din = I2S_GPIO_UNUSED},
    };
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(speaker, &config));
    ESP_ERROR_CHECK(i2s_channel_enable(speaker));
    ESP_ERROR_CHECK(gpio_set_level(17, 1));
}

void hu086_audio_write(const int16_t *mono, size_t count)
{
    int16_t stereo[256];
    while (count) {
        size_t frames = count > 128 ? 128 : count;
        for (size_t i = 0; i < frames; i++) stereo[2 * i] = stereo[2 * i + 1] = mono[i] / 8;
        size_t written = 0, bytes = frames * 2 * sizeof(*stereo);
        while (written < bytes) {
            size_t chunk = 0;
            ESP_ERROR_CHECK(i2s_channel_write(speaker, (const uint8_t *)stereo + written, bytes - written, &chunk, 1000));
            ESP_ERROR_CHECK(chunk ? ESP_OK : ESP_ERR_TIMEOUT);
            written += chunk;
        }
        mono += frames;
        count -= frames;
    }
}

void hu086_audio_stop(void)
{
    gpio_set_level(17, 0);
    if (speaker) {
        ESP_ERROR_CHECK(i2s_channel_disable(speaker));
        ESP_ERROR_CHECK(i2s_del_channel(speaker));
        speaker = NULL;
    }
}

static void message(const char *text)
{
    const char *rows[] = {text};
    hu086_text_screen("HU-086", rows, 1, 0);
    vTaskDelay(pdMS_TO_TICKS(1800));
}

static unsigned next_press(void)
{
    static unsigned previous;
    for (;;) {
        hu086_power_poll();
        unsigned current = hu086_buttons();
        unsigned edge = current & ~previous;
        previous = current;
        if (edge) return edge;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

static void log_press(const char *context, unsigned press)
{
    ESP_LOGI("hu086.nes", "%s press=0x%02x GPIO45/48/47/21=%d/%d/%d/%d", context, press,
             gpio_get_level(45), gpio_get_level(48), gpio_get_level(47), gpio_get_level(21));
}

static void select_rom(void)
{
    if (!card) {
        sdmmc_host_t host = SDMMC_HOST_DEFAULT();
        sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
        slot.width = 1;
        slot.clk = 10;
        slot.cmd = 9;
        slot.d0 = 11;
        slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
        esp_vfs_fat_sdmmc_mount_config_t mount = {.format_if_mount_failed = false, .max_files = 6};
        esp_err_t err = esp_vfs_fat_sdmmc_mount("/sdcard", &host, &slot, &mount, &card);
        if (err != ESP_OK) {
            card = NULL;
            ESP_LOGE("hu086.nes", "SD mount: %s", esp_err_to_name(err));
            message("SD mount failed (FAT32)");
            return;
        }
    }
    struct stat info;
    const char *directory = !stat("/sdcard/nes", &info) && S_ISDIR(info.st_mode) ? "/sdcard/nes" : "/sdcard";
    bool truncated;
    int count = hu086_rom_list(directory, entries, sizeof(entries) / sizeof(*entries), &truncated);
    if (count <= 0) {
        message(count < 0 ? "SD directory error" : "No .nes files found");
        return;
    }
    const char *rows[96];
    for (int i = 0; i < count; i++) rows[i] = entries[i].name;
    size_t selected = 0;
    for (;;) {
        hu086_text_screen(truncated ? "NES (first 96 files)" : "NES - SD card", rows, count, selected);
        unsigned press = next_press();
        log_press("ROM", press);
        if (press & ((1u << 4) | (1u << 7))) {
            ESP_LOGI("hu086.nes", "ROM selection cancelled");
            return;
        }
        if (press & ((1u << 0) | (1u << 1))) selected = (selected + count - 1) % count;
        if (press & ((1u << 3) | (1u << 2))) selected = (selected + 1) % count;
        if (!(press & ((1u << 5) | (1u << 6)))) continue;
        char path[512];
        int length = snprintf(path, sizeof(path), "%s/%s", directory, entries[selected].name);
        if (length < 0 || (size_t)length >= sizeof(path) || !hu086_rom_valid(path)) {
            ESP_LOGE("hu086.nes", "ROM validation rejected: selected=%u path_bytes=%d", (unsigned)selected, length);
            message("Unsupported/truncated ROM");
            continue;
        }
        ESP_LOGI("hu086.nes", "ROM launch: %s", path);
        hu086_text_screen("", NULL, 0, 0);
        hu086_nes_run(path);
        message("NES stopped - restarting");
        esp_restart();
    }
}

static void start_muse(void)
{
    esp_err_t err = hu086_boot_select_muse();
    if (err != ESP_OK) {
        ESP_LOGE("hu086.nes", "Muse selection: %s", esp_err_to_name(err));
        message("Muse validation failed");
        return;
    }
    if (card) ESP_ERROR_CHECK(esp_vfs_fat_sdcard_unmount("/sdcard", card));
    esp_restart();
}

void app_main(void)
{
    ESP_LOGI("hu086.nes", "board: HU-086; NES/Muse offline prototype");
    hu086_display_init();
    const char *rows[] = {"NES (SD card)", "Muse"};
    size_t selected = 0;
    bool ready = false;
    for (;;) {
        hu086_power_poll();
        hu086_text_screen("HU-086 Launcher", rows, 2, selected);
        if (!ready) {
            esp_err_t err = hu086_boot_confirm_menu();
            if (err != ESP_OK) {
                ESP_LOGE("hu086.nes", "Menu validation: %s", esp_err_to_name(err));
                message("Layout/image validation failed");
                continue;
            }
            ready = true;
        }
        unsigned press = next_press();
        log_press("MENU", press);
        if (press & 15) selected ^= 1;
        if (!(press & ((1u << 5) | (1u << 6)))) continue;
        if (selected) start_muse(); else select_rom();
    }
}
