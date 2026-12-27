#include "driver/gpio.h"
#include "driver/i2s_pdm.h"
#include "driver/i2s_std.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_codec_dev_defaults.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "esp_lv_adapter.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "muse_adapter_draw.h"
#include "muse_audio.h"
#include "muse_board.h"
#include "muse_mem.h"
#include "muse_press_order.h"
#include "muse_restart.h"
#if CONFIG_MUSE_HU086_NES_LAUNCHER
#include "hu086_boot.h"
#endif

#define LCD_W 320
#define LCD_H 240
#define DRAW_BUF_LINES 10
#define LCD_HOST SPI3_HOST
#define LCD_MOSI GPIO_NUM_39
#define LCD_SCK GPIO_NUM_40
#define LCD_DC GPIO_NUM_38
#define LCD_RST GPIO_NUM_41
#define LCD_BL GPIO_NUM_42
#define POWER_HOLD GPIO_NUM_1
#define POWER_KEY GPIO_NUM_2
#define AMP_ENABLE GPIO_NUM_17
#define SPK_BCLK GPIO_NUM_15
#define SPK_WS GPIO_NUM_16
#define SPK_DATA GPIO_NUM_7
#define MIC_CLK GPIO_NUM_5
#define MIC_DATA GPIO_NUM_4

static const char *TAG = "board.hu086";
static esp_lcd_panel_handle_t s_panel;
static i2s_chan_handle_t s_mic_rx;
static bool s_backlight_ready;
static bool s_return_attempted;
static int64_t s_return_since, s_power_since;
static bool s_power_long;
static muse_gpio_button_t s_keys[8], s_power;
static const gpio_num_t s_key_pins[] = {
    GPIO_NUM_18, GPIO_NUM_8, GPIO_NUM_46, GPIO_NUM_14,
    GPIO_NUM_45, GPIO_NUM_48, GPIO_NUM_47, GPIO_NUM_21,
};
static const unsigned s_key_events[] = {
    MUSE_BTN_UP, MUSE_BTN_LEFT, MUSE_BTN_RIGHT, MUSE_BTN_DOWN,
    MUSE_BTN_AUX_PRESS, MUSE_BTN_ENTER, MUSE_BTN_TALK_PRESS, MUSE_BTN_ESCAPE,
};

static esp_err_t safe_init(void)
{
    ESP_RETURN_ON_ERROR(gpio_set_level(POWER_HOLD, 1), TAG, "power hold level");
    ESP_RETURN_ON_ERROR(gpio_set_direction(POWER_HOLD, GPIO_MODE_OUTPUT), TAG, "power hold");
    ESP_RETURN_ON_ERROR(gpio_set_level(AMP_ENABLE, 0), TAG, "amplifier level");
    return gpio_set_direction(AMP_ENABLE, GPIO_MODE_OUTPUT);
}

static esp_err_t init(void)
{
    ESP_RETURN_ON_ERROR(safe_init(), TAG, "power");
    for (size_t i = 0; i < 8; i++) {
        ESP_RETURN_ON_ERROR(muse_gpio_button_init(&s_keys[i], s_key_pins[i]), TAG, "button");
        s_keys[i].pressed = gpio_get_level(s_key_pins[i]) == 0;
    }
    ESP_RETURN_ON_ERROR(muse_gpio_button_init(&s_power, POWER_KEY), TAG, "power button");
    s_power.pressed = gpio_get_level(POWER_KEY) == 0;
    return ESP_OK;
}

static lv_display_t *display_start(lv_indev_t **touch)
{
    *touch = NULL;
    if (gpio_set_level(LCD_BL, 1) != ESP_OK || gpio_set_direction(LCD_BL, GPIO_MODE_OUTPUT) != ESP_OK) {
        return NULL;
    }
    const spi_bus_config_t bus = {
        .mosi_io_num = LCD_MOSI, .miso_io_num = GPIO_NUM_NC,
        .sclk_io_num = LCD_SCK, .quadwp_io_num = GPIO_NUM_NC,
        .quadhd_io_num = GPIO_NUM_NC, .max_transfer_sz = LCD_W * DRAW_BUF_LINES * 2,
    };
    if (spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) {
        return NULL;
    }
    esp_lcd_panel_io_handle_t io = NULL;
    const esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num = GPIO_NUM_NC, .dc_gpio_num = LCD_DC,
        .spi_mode = 3, .pclk_hz = 40 * 1000 * 1000,
        .trans_queue_depth = 10, .lcd_cmd_bits = 8, .lcd_param_bits = 8,
    };
    const esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = LCD_RST, .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    if (esp_lcd_new_panel_io_spi(LCD_HOST, &io_cfg, &io) != ESP_OK ||
        esp_lcd_new_panel_st7789(io, &panel_cfg, &s_panel) != ESP_OK ||
        esp_lcd_panel_reset(s_panel) != ESP_OK || esp_lcd_panel_init(s_panel) != ESP_OK ||
        esp_lcd_panel_invert_color(s_panel, true) != ESP_OK ||
        esp_lcd_panel_swap_xy(s_panel, true) != ESP_OK ||
        esp_lcd_panel_mirror(s_panel, true, false) != ESP_OK ||
        esp_lcd_panel_disp_on_off(s_panel, true) != ESP_OK) {
        return NULL;
    }
    const ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0, .freq_hz = 5000, .clk_cfg = LEDC_AUTO_CLK,
    };
    const ledc_channel_config_t channel = {
        .gpio_num = LCD_BL, .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0, .timer_sel = LEDC_TIMER_0, .duty = 1023,
    };
    if (ledc_timer_config(&timer) != ESP_OK || ledc_channel_config(&channel) != ESP_OK) {
        return NULL;
    }
    s_backlight_ready = true;
    esp_lv_adapter_config_t adapter = ESP_LV_ADAPTER_DEFAULT_CONFIG();
    adapter.task_core_id = MUSE_UI_CORE;
    adapter.task_priority = MUSE_UI_PRIORITY;
    if (esp_lv_adapter_init(&adapter) != ESP_OK) {
        return NULL;
    }
    const esp_lv_adapter_display_config_t config = {
        .panel = s_panel, .panel_io = io,
        .profile = {
            .interface = ESP_LV_ADAPTER_PANEL_IF_OTHER,
            .rotation = ESP_LV_ADAPTER_ROTATE_0, .hor_res = LCD_W, .ver_res = LCD_H,
            .buffer_height = DRAW_BUF_LINES, .use_psram = false, .require_double_buffer = true,
        },
        .tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_NONE,
    };
    lv_display_t *display = esp_lv_adapter_register_display(&config);
    const esp_lv_adapter_draw_bitmap_callbacks_t draw = { .custom_draw_bitmap = muse_adapter_draw_bitmap };
    if (!display || esp_lv_adapter_set_draw_bitmap_callbacks(display, &draw, NULL) != ESP_OK ||
        esp_lv_adapter_start() != ESP_OK) {
        return NULL;
    }
    return display;
}

static bool display_lock(int timeout_ms)
{
    return esp_lv_adapter_lock(timeout_ms) == ESP_OK;
}

static void set_brightness(int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    if (s_backlight_ready) {
        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 1023 - pct * 1023 / 100);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
    }
}

static void panel_sleep(bool sleep)
{
    esp_lcd_panel_disp_sleep(s_panel, sleep);
}

static void audio_power(bool on)
{
    gpio_set_level(AMP_ENABLE, on ? 1 : 0);
}

static esp_err_t audio_init(esp_codec_dev_handle_t *spk, esp_codec_dev_handle_t *mic)
{
    i2s_chan_handle_t tx = NULL;
    i2s_chan_config_t tx_chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    tx_chan.auto_clear = true;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&tx_chan, &tx, NULL), TAG, "speaker channel");
    i2s_chan_config_t rx_chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    rx_chan.auto_clear = true;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&rx_chan, NULL, &s_mic_rx), TAG, "mic channel");
    const i2s_std_config_t tx_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(MUSE_AUDIO_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED, .bclk = SPK_BCLK, .ws = SPK_WS,
            .dout = SPK_DATA, .din = I2S_GPIO_UNUSED,
        },
    };
    const i2s_pdm_rx_config_t rx_cfg = {
        .clk_cfg = I2S_PDM_RX_CLK_DEFAULT_CONFIG(MUSE_AUDIO_RATE),
        .slot_cfg = I2S_PDM_RX_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = { .clk = MIC_CLK, .din = MIC_DATA },
    };
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(tx, &tx_cfg), TAG, "speaker I2S");
    ESP_RETURN_ON_ERROR(i2s_channel_init_pdm_rx_mode(s_mic_rx, &rx_cfg), TAG, "microphone PDM");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(tx), TAG, "speaker enable");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(s_mic_rx), TAG, "microphone enable");
    audio_codec_i2s_cfg_t data_cfg = { .port = I2S_NUM_1, .tx_handle = tx };
    const audio_codec_data_if_t *data = audio_codec_new_i2s_data(&data_cfg);
    ESP_RETURN_ON_FALSE(data, ESP_ERR_NO_MEM, TAG, "speaker data");
    esp_codec_dev_cfg_t dev_cfg = { .dev_type = ESP_CODEC_DEV_TYPE_OUT, .data_if = data };
    *spk = esp_codec_dev_new(&dev_cfg);
    *mic = NULL;
    return *spk ? ESP_OK : ESP_ERR_NO_MEM;
}

static esp_err_t mic_read(int16_t *mono, size_t frames)
{
    size_t count = 0;
    esp_err_t err = i2s_channel_read(s_mic_rx, mono, frames * sizeof(*mono), &count, pdMS_TO_TICKS(1000));
    return err != ESP_OK ? err : count == frames * sizeof(*mono) ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

#if CONFIG_MUSE_HU086_NES_LAUNCHER
static void return_to_menu_task(void *arg)
{
    (void)arg;
    esp_err_t err = hu086_boot_menu_armed() ? ESP_OK : hu086_boot_return_menu();
    if (err == ESP_OK) muse_restart_soon(MUSE_RESTART_OTHER);
    else ESP_LOGE(TAG, "NES/Muse menu selection failed: %s", esp_err_to_name(err));
    vTaskDelete(NULL);
}
#endif

static void return_to_factory(void)
{
#if CONFIG_MUSE_HU086_NES_LAUNCHER
    if (xTaskCreate(return_to_menu_task, "hu086_menu", 8192, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "NES/Muse menu task allocation failed");
    }
#else
    const esp_partition_t *factory = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, "factory");
    if (!factory || factory->address != 0x10000 || factory->size != 0x400000) {
        ESP_LOGE(TAG, "original factory partition not found");
        return;
    }
    esp_err_t err = esp_ota_set_boot_partition(factory);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "factory selection failed: %s", esp_err_to_name(err));
        return;
    }
    muse_restart_soon(MUSE_RESTART_OTHER);
#endif
}

static unsigned poll_buttons(void)
{
    unsigned events = 0;
    for (size_t i = 0; i < 8; i++) {
        unsigned edge = muse_gpio_button_poll(&s_keys[i]);
        unsigned mapped = (edge & MUSE_BTN_TALK_PRESS) ? s_key_events[i] : 0;
        if ((edge & MUSE_BTN_TALK_RELEASE) && (i == 4 || i == 6)) {
            mapped |= i == 4 ? MUSE_BTN_AUX_RELEASE : MUSE_BTN_TALK_RELEASE;
        }
        events |= muse_input_press_seen_for(mapped);
    }
    unsigned power = muse_gpio_button_poll(&s_power);
    events |= muse_input_press_seen_for(power << 10);
    int64_t now = esp_timer_get_time();
    if (s_power.pressed) {
        if (!s_power_since) s_power_since = now;
        if (!s_power_long && now - s_power_since >= 1500000) {
            s_power_long = true;
            events |= MUSE_BTN_POWER_LONG;
        }
    } else {
        s_power_since = 0;
        s_power_long = false;
    }
    if (s_keys[5].pressed && s_keys[7].pressed) {
        if (!s_return_since) s_return_since = now;
        if (!s_return_attempted && now - s_return_since >= 2000000) {
            s_return_attempted = true;
            return_to_factory();
        }
    } else {
        s_return_since = 0;
        s_return_attempted = false;
    }
    return events;
}

static esp_err_t power_off(void)
{
    audio_power(false);
    set_brightness(0);
    if (s_panel) esp_lcd_panel_disp_on_off(s_panel, false);
    while (gpio_get_level(POWER_KEY) == 0) vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(POWER_HOLD, 0);
    return ESP_ERR_NOT_SUPPORTED;
}

static bool safe_key(void)
{
    return muse_gpio_safe_key(GPIO_NUM_47, true);
}

static void safe_display_off(void)
{
    muse_board_pin_hold(LCD_BL, 1);
}

static const muse_board_t s_board = {
    .name = "HU-086", .width = LCD_W, .height = LCD_H,
    .round = false, .touch = false, .keyboard = true, .diagonal_in = 2.4f,
    .talk_button = "A", .aux_button = "B", .wake_button = "power",
    .power_button = "power", .frame_ms = 40, .flat_menu_hints = true,
    .talk_hint = { LV_ALIGN_BOTTOM_RIGHT, -6, -6 },
    .aux_hint = { LV_ALIGN_TOP_RIGHT, -6, 6 },
    .init = init, .safe_init = safe_init, .safe_key = safe_key,
    .safe_display_off = safe_display_off,
    .display_start = display_start, .display_lock = display_lock,
    .display_unlock = esp_lv_adapter_unlock, .set_brightness = set_brightness,
    .panel_sleep = panel_sleep, .audio_init = audio_init, .audio_power = audio_power,
    .mic_read = mic_read, .mic_slot = 0, .poll_buttons = poll_buttons, .power_off = power_off,
};

const muse_board_t *muse_board_get(void)
{
    return &s_board;
}
