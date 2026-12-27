#include "platform.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "noftypes.h"
#include "bitmap.h"
#include "event.h"
#include "gui.h"
#include "log.h"
#include "nofconfig.h"
#include "nofrendo.h"
#include "nes/nesinput.h"
#include "osd.h"
#include "vid_drv.h"

typedef void (*audio_function_t)(void *, int);
static _Atomic(audio_function_t) audio_callback;
static atomic_bool audio_stopping;
static TaskHandle_t audio_task, emulation_task;
static esp_timer_handle_t clock_timer;
static void (*clock_function)(void);
static uint16_t palette[256];
static TickType_t last_idle_tick;

static void emulation_yield(void)
{
    TickType_t now = xTaskGetTickCount();
    if ((TickType_t)(now - last_idle_tick) < pdMS_TO_TICKS(20)) return;
    vTaskDelay(1);
    last_idle_tick = xTaskGetTickCount();
}

void *mem_alloc(int size, bool fast)
{
    if (size <= 0) return NULL;
    uint32_t preferred = fast ? MALLOC_CAP_INTERNAL : MALLOC_CAP_SPIRAM;
    return heap_caps_malloc_prefer((size_t)size, 2, preferred | MALLOC_CAP_8BIT, MALLOC_CAP_8BIT);
}

static bool config_open(void) { return false; }
static void config_close(void) {}
static int config_int(const char *group, const char *key, int fallback) { return fallback; }
static const char *config_string(const char *group, const char *key, const char *fallback) { return fallback; }
static void config_set_int(const char *group, const char *key, int value) {}
static void config_set_string(const char *group, const char *key, const char *value) {}
config_t config = {config_open, config_close, config_int, config_string, config_set_int, config_set_string, NULL};

static void audio_worker(void *argument)
{
    int16_t samples[256];
    while (!atomic_load(&audio_stopping)) {
        audio_function_t callback = atomic_load(&audio_callback);
        if (callback) callback(samples, 256); else memset(samples, 0, sizeof(samples));
        hu086_audio_write(samples, 256);
    }
    xTaskNotifyGive(emulation_task);
    vTaskDelete(NULL);
}

static void stop_audio(void)
{
    if (!audio_task) return;
    atomic_store(&audio_stopping, true);
    ESP_ERROR_CHECK(ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(2000)) ? ESP_OK : ESP_ERR_TIMEOUT);
    audio_task = NULL;
    atomic_store(&audio_callback, NULL);
    hu086_audio_stop();
}

void osd_setsound(void (*callback)(void *, int))
{
    atomic_store(&audio_callback, callback);
}

void osd_getsoundinfo(sndinfo_t *info)
{
    info->sample_rate = 32000;
    info->bps = 16;
}

static bitmap_t *video_surface;
static int video_init(int width, int height)
{
    if (width != 256 || height != 240) return -1;
    if (!video_surface) video_surface = bmp_create(width, height, 0);
    return video_surface ? 0 : -1;
}
static void video_shutdown(void)
{
    if (video_surface) bmp_destroy(&video_surface);
}
static int video_mode(int width, int height) { return video_init(width, height); }
static void video_palette(rgb_t *colors)
{
    for (int i = 0; i < 256; i++) {
        uint16_t color = ((colors[i].r >> 3) << 11) | ((colors[i].g >> 2) << 5) | (colors[i].b >> 3);
        palette[i] = __builtin_bswap16(color);
    }
}
static void video_clear(uint8 color)
{
    if (video_surface) bmp_clear(video_surface, color);
}
static bitmap_t *video_lock(void) { return video_surface; }
static void video_unlock(int count, rect_t *rectangles) {}
static void video_blit(bitmap_t *bitmap, int count, rect_t *rectangles)
{
    hu086_nes_frame((const uint8_t *const *)bitmap->line, palette);
    last_idle_tick = xTaskGetTickCount();
}
static viddriver_t video = {
    "HU-086 ST7789", video_init, video_shutdown, video_mode, video_palette,
    video_clear, video_lock, video_unlock, video_blit, false,
};

void osd_getvideoinfo(vidinfo_t *info)
{
    info->default_width = 256;
    info->default_height = 240;
    info->driver = &video;
}

void osd_getinput(void)
{
    static unsigned previous;
    static int64_t chord_since;
    const int events[] = {
        event_joypad1_up, event_joypad1_left, event_joypad1_right, event_joypad1_down,
        event_joypad1_b, event_joypad1_start, event_joypad1_a, event_joypad1_select,
    };
    hu086_power_poll();
    unsigned buttons = hu086_buttons();
    unsigned changed = buttons ^ previous;
    if (changed) ESP_LOGI("hu086.nes", "GAME buttons=0x%02x", buttons);
    previous = buttons;
    for (unsigned i = 0; i < 8; i++) {
        if (!(changed & (1u << i))) continue;
        event_t handler = event_get(events[i]);
        if (handler) handler(buttons & (1u << i) ? INP_STATE_MAKE : INP_STATE_BREAK);
    }
    if ((buttons & 0xa0) == 0xa0) {
        if (!chord_since) chord_since = esp_timer_get_time();
        if (esp_timer_get_time() - chord_since >= 2000000) {
            stop_audio();
            main_quit();
        }
    } else chord_since = 0;
    emulation_yield();
}

void osd_getmouse(int *x, int *y, int *button) { *x = 0; *y = 0; *button = 0; }
static int log_line(const char *text) { return printf("%s", text); }

int osd_init(void)
{
    nofrendo_log_chain_logfunc(log_line);
    hu086_audio_init();
    emulation_task = xTaskGetCurrentTaskHandle();
    last_idle_tick = xTaskGetTickCount();
    atomic_store(&audio_stopping, false);
    return xTaskCreate(audio_worker, "nes-audio", 4096, NULL, 4, &audio_task) == pdPASS ? 0 : -1;
}

void osd_shutdown(void)
{
    stop_audio();
    if (clock_timer) {
        ESP_ERROR_CHECK(esp_timer_stop(clock_timer));
        ESP_ERROR_CHECK(esp_timer_delete(clock_timer));
        clock_timer = NULL;
    }
}

static void tick(void *argument) { clock_function(); }
int osd_installtimer(int frequency, void *function, int function_size, void *counter, int counter_size)
{
    if (frequency <= 0 || frequency > 1000 || clock_timer) return -1;
    clock_function = (void (*)(void))function;
    esp_timer_create_args_t args = {.callback = tick, .name = "nes-clock"};
    esp_err_t error = esp_timer_create(&args, &clock_timer);
    if (error == ESP_OK) error = esp_timer_start_periodic(clock_timer, 1000000 / frequency);
    return error == ESP_OK ? 0 : -1;
}

int osd_main(int argc, char *argv[])
{
    return argc == 1 && argv[0] ? main_loop(argv[0], system_nes) : -1;
}

void osd_fullname(char *destination, const char *source)
{
    snprintf(destination, PATH_MAX, "%s", source);
}

char *osd_newextension(char *path, char *extension)
{
    size_t length = strlen(path);
    if (length >= 4 && strlen(extension) == 4) memcpy(path + length - 4, extension, 4);
    return path;
}

int osd_makesnapname(char *filename, int length) { return -1; }

void hu086_nes_run(const char *path)
{
    char *arguments[] = {(char *)path};
    UBaseType_t priority = uxTaskPriorityGet(NULL);
    vTaskPrioritySet(NULL, tskIDLE_PRIORITY + 1);
    int result = nofrendo_main(1, arguments);
    osd_shutdown();
    vTaskPrioritySet(NULL, priority);
    ESP_LOGI("hu086.nes", "Nofrendo finished: %d", result);
}
