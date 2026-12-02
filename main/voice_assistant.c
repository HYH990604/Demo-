#include "voice_assistant.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_camera.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "img_converters.h"

#include "ai_client.h"
#include "ai_settings.h"
#include "audio_app.h"
#include "camera/camera.h"
#include "deepseek_ocr.h"
#include "deepseek_vision.h"
#include "deepseek_voice.h"
#include "lcd.h"
#include "net_cancel.h"
#include "tool_app.h"
#include "ui.h"

static const char *TAG = "voice_ai";

#define VOICE_ANSWER_SIZE 8192
#define VOICE_TEXT_SIZE   512
#define VOICE_PCM_TOO_SHORT 1599

#define VOICE_STATUS_COLOR  0x00FFC107
#define VOICE_SPEAK_COLOR   0x0000E5FF
#define VOICE_READY_COLOR   0x0000FF9C

#define VOICE_MALLOC_CAPS   (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

static volatile bool s_recording = false;
static volatile bool s_busy = false;
static volatile bool s_cancel = false;
static volatile uint32_t s_generation = 0;

typedef struct {
    int16_t *pcm;
    size_t samples;
    uint32_t generation;
} voice_request_t;

// Streaming answer assembled by on_ai_delta: a sentence buffer followed by its
// current length.  The layout lets the sentence text start right after the
// "started" flag.
typedef struct {
    bool started;
    char sentence[512];
    size_t length;
} stream_state_t;

static void ui_show_question(const char *text)
{
    if (lvgl_lock(-1)) {
        ui_ai_show_question(text);
        lvgl_unlock();
    }
}

static void ui_show_answer(const char *text)
{
    if (lvgl_lock(-1)) {
        ui_ai_show_answer(text);
        lvgl_unlock();
    }
}

static void ui_show_error(const char *text)
{
    if (lvgl_lock(-1)) {
        ui_ai_show_error(text);
        lvgl_unlock();
    }
}

static void ui_show_status(const char *text, uint32_t color)
{
    if (lvgl_lock(-1)) {
        ui_ai_set_status(text, color);
        lvgl_unlock();
    }
}

// ---------------------------------------------------------------------------
// Sentence level TTS queue
// ---------------------------------------------------------------------------

static QueueHandle_t s_tts_queue = NULL;
static SemaphoreHandle_t s_tts_done = NULL;
static TaskHandle_t s_tts_task = NULL;
static volatile bool s_tts_abort = false;
static volatile bool s_tts_finish = false;

static void tts_task(void *arg)
{
    char *text = NULL;

    (void)arg;

    while (1) {
        if (xQueueReceive(s_tts_queue, &text, 10) != pdTRUE) {
            if (s_tts_finish) {
                if (s_tts_done != NULL) {
                    xSemaphoreGive(s_tts_done);
                }
                s_tts_task = NULL;
                vTaskDelete(NULL);
            }
            continue;
        }

        if (text == NULL) {
            continue;
        }

        if (!s_tts_abort) {
            if (lvgl_lock(-1)) {
                ui_ai_set_status("SPEAKING...", VOICE_SPEAK_COLOR);
                lvgl_unlock();
            }
            ESP_LOGI(TAG, "sentence TTS (%u bytes)\n", (unsigned)strlen(text));
            if (deepseek_tts_speak(text) != ESP_OK) {
                ESP_LOGW(TAG, "sentence TTS failed\n");
            }
        }

        free(text);
    }
}

static void tts_enqueue(const char *text)
{
    if (s_tts_abort || text == NULL || text[0] == '\0' || s_tts_queue == NULL) {
        return;
    }

    size_t length = strlen(text) + 1;
    char *copy = heap_caps_malloc(length, VOICE_MALLOC_CAPS);
    if (copy == NULL) {
        return;
    }
    memcpy(copy, text, length);

    if (s_tts_task == NULL) {
        BaseType_t ret = xTaskCreatePinnedToCore(tts_task, "tts_stream", 10240,
                                                 NULL, 4, &s_tts_task,
                                                 tskNO_AFFINITY);
        if (ret != pdPASS) {
            s_tts_task = NULL;
            s_tts_abort = true;
            ESP_LOGE(TAG, "sentence TTS task create failed\n");
            free(copy);
            return;
        }
    }

    if (xQueueSend(s_tts_queue, &copy, 0) != pdTRUE) {
        ESP_LOGW(TAG, "sentence TTS queue full\n");
        free(copy);
    }
}

static void tts_queue_abort(void)
{
    s_tts_abort = true;

    if (s_tts_queue != NULL) {
        char *text = NULL;
        while (xQueueReceive(s_tts_queue, &text, 0) == pdTRUE) {
            free(text);
        }
    }
}

static void tts_queue_start(void)
{
    tts_queue_abort();

    s_tts_queue = xQueueCreate(8, sizeof(char *));
    s_tts_done = xSemaphoreCreateBinary();
    s_tts_abort = false;
    s_tts_finish = false;

    if (s_tts_queue == NULL || s_tts_done == NULL) {
        s_tts_finish = true;
        s_tts_abort = true;
        ESP_LOGE(TAG, "sentence TTS queue alloc failed\n");
    }
}

static void tts_queue_finish(void)
{
    s_tts_finish = true;

    if (s_tts_queue != NULL && s_tts_done != NULL) {
        xSemaphoreTake(s_tts_done, portMAX_DELAY);
    }
}

static void tts_queue_cleanup(void)
{
    if (s_tts_task != NULL && s_tts_done != NULL) {
        // Make sure a task left over from an aborted request exits before the
        // queue it reads from is destroyed.
        s_tts_finish = true;
        xSemaphoreTake(s_tts_done, portMAX_DELAY);
    }

    if (s_tts_queue != NULL) {
        char *text = NULL;
        while (xQueueReceive(s_tts_queue, &text, 0) == pdTRUE) {
            free(text);
        }
        vQueueDelete(s_tts_queue);
        s_tts_queue = NULL;
    }

    if (s_tts_done != NULL) {
        vQueueDelete(s_tts_done);
        s_tts_done = NULL;
    }

    s_tts_task = NULL;
    s_tts_finish = false;
}

static bool sentence_boundary(const char *text)
{
    return strstr(text, "。") != NULL ||
           strstr(text, "，") != NULL ||
           strstr(text, "？") != NULL ||
           strstr(text, "；") != NULL ||
           strchr(text, '.') != NULL ||
           strchr(text, '!') != NULL ||
           strchr(text, '?') != NULL ||
           strchr(text, ';') != NULL ||
           strchr(text, '\n') != NULL;
}

static void stream_flush_sentence(stream_state_t *state)
{
    if (state->length == 0) {
        return;
    }

    state->sentence[state->length] = '\0';
    tts_enqueue(state->sentence);
    state->length = 0;
    state->sentence[0] = '\0';
}

static void on_ai_delta(const char *text, void *ctx)
{
    stream_state_t *state = (stream_state_t *)ctx;

    if (s_cancel || text == NULL || text[0] == '\0') {
        return;
    }

    if (!state->started) {
        ui_ai_stream_begin();
        state->started = true;
    }

    ui_ai_stream_append(text);

    size_t length = strlen(text);
    if (state->length + length > 510) {
        stream_flush_sentence(state);
    }
    if (length > 510) {
        length = 511;
    }

    memcpy(state->sentence + state->length, text, length);
    state->length += length;
    state->sentence[state->length] = '\0';

    if (sentence_boundary(state->sentence) || state->length > 299) {
        stream_flush_sentence(state);
    }
}

static void finish_task(void)
{
    s_busy = false;
}

// ---------------------------------------------------------------------------
// Camera capture helpers
// ---------------------------------------------------------------------------

static camera_fb_t *camera_capture_settled(void)
{
    if (!camera_lock(1000)) {
        return NULL;
    }

    for (int i = 0; i < 3; i++) {
        camera_fb_t *fb = esp_camera_fb_get();
        if (fb != NULL) {
            esp_camera_fb_return(fb);
        }
        vTaskDelay(8);
    }

    camera_fb_t *fb = esp_camera_fb_get();
    if (fb == NULL) {
        camera_unlock();
        return NULL;
    }

    ESP_LOGI(TAG, "capture %ux%u len=%u fmt=%d\n",
             (unsigned)fb->width, (unsigned)fb->height,
             (unsigned)fb->len, fb->format);

    return fb;
}

static void show_photo_thumb(camera_fb_t *fb)
{
    if (fb == NULL || fb->format != PIXFORMAT_RGB565 ||
        fb->width == 0 || fb->height == 0) {
        return;
    }

    uint16_t width;
    uint16_t height;

    if (fb->width >= fb->height) {
        width = 120;
        height = 90;
    } else {
        width = 90;
        height = 120;
    }

    uint16_t *thumb = heap_caps_malloc((size_t)width * height * sizeof(uint16_t),
                                       VOICE_MALLOC_CAPS);
    if (thumb == NULL) {
        return;
    }

    const uint16_t *src = (const uint16_t *)fb->buf;
    for (int y = 0; y < height; y++) {
        size_t sy = (size_t)y * fb->height / height;
        for (int x = 0; x < width; x++) {
            size_t sx = (size_t)x * fb->width / width;
            thumb[(size_t)y * width + x] = src[sy * fb->width + sx];
        }
    }

    if (lvgl_lock(-1)) {
        ui_ai_show_image(thumb, width, height);
        lvgl_unlock();
    }

    free(thumb);
}

static bool encode_capture(camera_fb_t *fb, uint8_t **jpeg, size_t *jpeg_len)
{
    uint8_t *flipped = NULL;
    camera_fb_t copy;

    if (fb->format == PIXFORMAT_RGB565) {
        size_t width = fb->width;
        size_t height = fb->height;
        size_t length = width * height * 2;

        flipped = heap_caps_malloc(length, VOICE_MALLOC_CAPS);
        if (flipped != NULL) {
            const uint16_t *src = (const uint16_t *)fb->buf;
            uint16_t *dst = (uint16_t *)flipped;

            for (size_t y = 0; y < height; y++) {
                const uint16_t *row = src + (height - 1 - y) * width;
                for (size_t x = 0; x < width; x++) {
                    dst[y * width + x] = row[x];
                }
            }

            memcpy(&copy, fb, sizeof(copy));
            copy.buf = flipped;
            copy.len = length;
            copy.width = width;
            copy.height = height;
            fb = &copy;
        }
    }

    show_photo_thumb(fb);
    bool ok = frame2jpg(fb, 82, jpeg, jpeg_len);
    free(flipped);
    return ok;
}

static void save_last_photo(const uint8_t *jpeg, size_t length)
{
    FILE *file = fopen("/spiffs/last_photo.jpg", "wb");
    if (file == NULL) {
        return;
    }
    fwrite(jpeg, 1, length, file);
    fclose(file);
}

static esp_err_t capture_vision(const char *prompt, char *answer,
                                size_t answer_size)
{
    camera_fb_t *fb = camera_capture_settled();
    if (fb == NULL) {
        return ESP_FAIL;
    }

    uint8_t *jpeg = NULL;
    size_t jpeg_len = 0;
    bool ok = encode_capture(fb, &jpeg, &jpeg_len);
    esp_camera_fb_return(fb);
    camera_unlock();

    if (!ok || jpeg == NULL || jpeg_len <= 99) {
        free(jpeg);
        return ESP_FAIL;
    }

    save_last_photo(jpeg, jpeg_len);
    esp_err_t err = deepseek_vision_ask(jpeg, jpeg_len, prompt, answer,
                                        answer_size);
    free(jpeg);
    return err;
}

// ---------------------------------------------------------------------------
// Vision / OCR tasks
// ---------------------------------------------------------------------------

static void vision_task(void *arg)
{
    uint32_t generation = (uint32_t)(uintptr_t)arg;

    char *answer = heap_caps_malloc(VOICE_ANSWER_SIZE, VOICE_MALLOC_CAPS);
    if (answer == NULL) {
        if (!s_cancel) {
            ui_show_error("内存不足，识图失败");
        }
        finish_task();
        vTaskDelete(NULL);
        return;
    }
    answer[0] = '\0';

    ui_show_question("拍照识图");
    ui_show_status("CAMERA...", VOICE_STATUS_COLOR);

    esp_err_t err = capture_vision(
        "请描述这张图片里的内容，指出重要信息，用简洁中文回答。",
        answer, VOICE_ANSWER_SIZE);

    if (s_cancel || generation != s_generation) {
        free(answer);
        finish_task();
        vTaskDelete(NULL);
        return;
    }

    if (err != ESP_OK || answer[0] == '\0') {
        ui_show_error(answer[0] != '\0' ? answer : "识图失败");
        free(answer);
        finish_task();
        vTaskDelete(NULL);
        return;
    }

    ui_show_answer(answer);
    ui_show_status("SPEAKING...", VOICE_SPEAK_COLOR);
    if (deepseek_tts_speak(answer) != ESP_OK && !s_cancel) {
        ESP_LOGW(TAG, "TTS failed\n");
    }
    if (!s_cancel) {
        ui_show_status("READY", VOICE_READY_COLOR);
    }

    free(answer);
    finish_task();
    vTaskDelete(NULL);
}

static void copy_utf8_prefix(const char *src, char *dst, size_t max_bytes)
{
    size_t length = strlen(src);

    if (length >= max_bytes) {
        length = max_bytes - 1;
        while (length > 0 && ((uint8_t)src[length] & 0xC0) == 0x80) {
            length--;
        }
    }

    memcpy(dst, src, length);
    dst[length] = '\0';
}

static void ocr_task(void *arg)
{
    uint32_t generation = (uint32_t)(uintptr_t)arg;

    char *ocr_text = heap_caps_malloc(VOICE_ANSWER_SIZE, VOICE_MALLOC_CAPS);
    char *answer = heap_caps_malloc(VOICE_ANSWER_SIZE, VOICE_MALLOC_CAPS);
    if (ocr_text == NULL || answer == NULL) {
        free(ocr_text);
        free(answer);
        if (!s_cancel) {
            ui_show_error("内存不足，OCR 失败");
        }
        finish_task();
        vTaskDelete(NULL);
        return;
    }
    ocr_text[0] = '\0';
    answer[0] = '\0';

    if (s_cancel || generation != s_generation) {
        free(ocr_text);
        free(answer);
        finish_task();
        vTaskDelete(NULL);
        return;
    }

    ui_show_status("CAMERA...", VOICE_STATUS_COLOR);
    camera_fb_t *fb = camera_capture_settled();

    if (s_cancel || generation != s_generation) {
        if (fb != NULL) {
            esp_camera_fb_return(fb);
            camera_unlock();
        }
        free(ocr_text);
        free(answer);
        finish_task();
        vTaskDelete(NULL);
        return;
    }

    if (fb == NULL) {
        ui_show_error("摄像头拍照失败");
        free(ocr_text);
        free(answer);
        finish_task();
        vTaskDelete(NULL);
        return;
    }

    uint8_t *jpeg = NULL;
    size_t jpeg_len = 0;
    bool ok = encode_capture(fb, &jpeg, &jpeg_len);
    esp_camera_fb_return(fb);
    camera_unlock();

    if (s_cancel || generation != s_generation) {
        free(jpeg);
        free(ocr_text);
        free(answer);
        finish_task();
        vTaskDelete(NULL);
        return;
    }

    if (!ok || jpeg == NULL || jpeg_len <= 99) {
        free(jpeg);
        ui_show_error("图片编码失败");
        free(ocr_text);
        free(answer);
        finish_task();
        vTaskDelete(NULL);
        return;
    }

    save_last_photo(jpeg, jpeg_len);
    ui_show_status("OCR...", VOICE_STATUS_COLOR);

    esp_err_t err = deepseek_ocr_image(jpeg, jpeg_len, ocr_text,
                                       VOICE_ANSWER_SIZE);
    free(jpeg);

    if (s_cancel || generation != s_generation) {
        free(ocr_text);
        free(answer);
        finish_task();
        vTaskDelete(NULL);
        return;
    }

    if (err != ESP_OK || ocr_text[0] == '\0') {
        ui_show_error(ocr_text[0] != '\0' ? ocr_text : "OCR 识别失败");
        free(ocr_text);
        free(answer);
        finish_task();
        vTaskDelete(NULL);
        return;
    }

    char brief[VOICE_TEXT_SIZE];
    snprintf(brief, sizeof(brief), "拍照 OCR：%s", ocr_text);
    copy_utf8_prefix(brief, brief, sizeof(brief));
    ui_show_question(brief);

    size_t question_size = strlen(ocr_text) + 128;
    char *question = heap_caps_malloc(question_size, VOICE_MALLOC_CAPS);
    if (question == NULL) {
        if (!s_cancel) {
            ui_show_error("内存不足，OCR 提问失败");
        }
        free(ocr_text);
        free(answer);
        finish_task();
        vTaskDelete(NULL);
        return;
    }

    snprintf(question, question_size,
             "以下是图片 OCR 识别出的文字，请整理并概括主要内容：\n%s",
             ocr_text);
    free(ocr_text);

    ui_show_status("THINKING...", VOICE_STATUS_COLOR);
    err = ai_client_ask(question, answer, VOICE_ANSWER_SIZE);
    free(question);

    if (s_cancel || generation != s_generation) {
        free(answer);
        finish_task();
        vTaskDelete(NULL);
        return;
    }

    if (err != ESP_OK || answer[0] == '\0') {
        ui_show_error(answer[0] != '\0' ? answer : "AI 请求失败");
        free(answer);
        finish_task();
        vTaskDelete(NULL);
        return;
    }

    ui_show_answer(answer);
    ui_show_status("SPEAKING...", VOICE_SPEAK_COLOR);
    if (deepseek_tts_speak(answer) != ESP_OK && !s_cancel) {
        ESP_LOGW(TAG, "TTS failed\n");
    }
    if (!s_cancel && generation == s_generation) {
        ui_show_status("READY", VOICE_READY_COLOR);
    }

    free(answer);
    finish_task();
    vTaskDelete(NULL);
}

// ---------------------------------------------------------------------------
// Voice pipeline
// ---------------------------------------------------------------------------

static void voice_pipeline_task(void *arg)
{
    voice_request_t *req = (voice_request_t *)arg;
    if (req == NULL) {
        finish_task();
        vTaskDelete(NULL);
        return;
    }

    uint32_t generation = req->generation;
    int16_t *pcm = req->pcm;
    size_t samples = req->samples;
    free(req);

    char *text = heap_caps_malloc(VOICE_TEXT_SIZE, VOICE_MALLOC_CAPS);
    char *answer = heap_caps_malloc(VOICE_ANSWER_SIZE, VOICE_MALLOC_CAPS);
    if (text == NULL || answer == NULL) {
        if (!s_cancel) {
            ui_show_error("内存不足，语音处理失败");
        }
        free(pcm);
        free(text);
        free(answer);
        finish_task();
        vTaskDelete(NULL);
        return;
    }
    text[0] = '\0';
    answer[0] = '\0';

    if (s_cancel || generation != s_generation) {
        free(pcm);
        free(text);
        free(answer);
        finish_task();
        vTaskDelete(NULL);
        return;
    }

    ui_show_status("ASR...", VOICE_STATUS_COLOR);
    esp_err_t err = deepseek_asr(pcm, samples, text, VOICE_TEXT_SIZE);
    free(pcm);

    if (s_cancel || generation != s_generation) {
        free(text);
        free(answer);
        finish_task();
        vTaskDelete(NULL);
        return;
    }

    if (err != ESP_OK || text[0] == '\0') {
        ui_show_error(text[0] != '\0' ? text : "语音识别失败");
        free(text);
        free(answer);
        finish_task();
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "ASR: %s\n", text);

    tool_result_t tool = tool_app_try_handle(text);
    if (tool.handled) {
        ui_show_question(text);

        if (tool.photo) {
            ui_show_status("CAMERA...", VOICE_STATUS_COLOR);
            err = capture_vision(text, answer, VOICE_ANSWER_SIZE);

            if (s_cancel || generation != s_generation) {
                free(text);
                free(answer);
                finish_task();
                vTaskDelete(NULL);
                return;
            }

            if (err != ESP_OK || answer[0] == '\0') {
                ui_show_error(answer[0] != '\0' ? answer : "识图失败");
                free(text);
                free(answer);
                finish_task();
                vTaskDelete(NULL);
                return;
            }

            ui_show_answer(answer);
            tool.speak = true;
        } else {
            snprintf(answer, VOICE_ANSWER_SIZE, "%s", tool.reply);
            ui_show_answer(answer);
        }

        if (tool.speak) {
            ui_show_status("SPEAKING...", VOICE_SPEAK_COLOR);
            deepseek_tts_speak(answer);
        }
        if (!s_cancel && generation == s_generation) {
            ui_show_status("READY", VOICE_READY_COLOR);
        }

        free(text);
        free(answer);
        finish_task();
        vTaskDelete(NULL);
        return;
    }

    ui_show_question(text);
    tts_queue_start();

    stream_state_t state;
    memset(&state, 0, sizeof(state));

    err = ai_client_ask_stream(text, answer, VOICE_ANSWER_SIZE,
                               on_ai_delta, &state);

    if (s_cancel || generation != s_generation) {
        tts_queue_abort();
        tts_queue_cleanup();
        if (state.started) {
            ui_ai_stream_end();
        }
        free(text);
        free(answer);
        finish_task();
        vTaskDelete(NULL);
        return;
    }

    if (state.started) {
        ui_ai_stream_end();
    }

    if (err != ESP_OK || answer[0] == '\0') {
        tts_queue_abort();
        tts_queue_cleanup();
        ui_show_error(answer[0] != '\0' ? answer : "AI 请求失败");
        free(text);
        free(answer);
        finish_task();
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "AI: %.120s\n", answer);
    if (!state.started) {
        ui_show_answer(answer);
    }

    if (s_tts_abort) {
        tts_queue_abort();
        tts_queue_cleanup();
        if (!s_cancel && generation == s_generation) {
            ui_show_status("SPEAKING...", VOICE_SPEAK_COLOR);
            deepseek_tts_speak(answer);
        }
    } else {
        stream_flush_sentence(&state);
        tts_queue_finish();
        tts_queue_cleanup();
    }

    if (!s_cancel && generation == s_generation) {
        ui_show_status("READY", VOICE_READY_COLOR);
    }

    free(text);
    free(answer);
    finish_task();
    vTaskDelete(NULL);
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

void voice_assistant_init(void)
{
}

bool voice_assistant_begin(void)
{
    if (s_recording || s_busy) {
        return false;
    }

    if (!deepseek_voice_configured()) {
        ui_show_error("未配置 DeepSeek API Key，请编辑 main/ai_config.h");
        return false;
    }

    if (!audio_app_record_start()) {
        ui_show_error("麦克风忙，无法录音");
        return false;
    }

    s_cancel = false;
    net_cancel_reset();
    s_recording = true;
    ui_show_status("LISTENING...", VOICE_STATUS_COLOR);
    return true;
}

void voice_assistant_end(void)
{
    if (!s_recording) {
        return;
    }

    s_recording = false;

    size_t samples = 0;
    int16_t *pcm = audio_app_record_stop(&samples);
    if (pcm == NULL || samples <= VOICE_PCM_TOO_SHORT) {
        free(pcm);
        ui_show_error("说话太短，请按住按钮说完整一句话");
        return;
    }

    voice_request_t *req = heap_caps_malloc(sizeof(voice_request_t),
                                            VOICE_MALLOC_CAPS);
    if (req == NULL) {
        free(pcm);
        ui_show_error("内存不足");
        return;
    }

    req->pcm = pcm;
    req->samples = samples;
    req->generation = ++s_generation;
    s_busy = true;

    BaseType_t ret = xTaskCreatePinnedToCore(voice_pipeline_task, "voice_ai",
                                             10240, req, 4, NULL,
                                             tskNO_AFFINITY);
    if (ret != pdPASS) {
        free(pcm);
        free(req);
        s_busy = false;
        ui_show_error("无法启动语音处理任务");
    }
}

void voice_assistant_abort(void)
{
    s_cancel = true;
    s_generation++;
    net_cancel_request();
    tts_queue_abort();
    audio_app_stop();

    if (s_recording) {
        s_recording = false;
        size_t samples = 0;
        int16_t *pcm = audio_app_record_stop(&samples);
        free(pcm);
    }
}

bool voice_assistant_is_recording(void)
{
    return s_recording;
}

bool voice_assistant_vision(void)
{
    if (s_busy || s_recording) {
        return false;
    }

    if (!deepseek_voice_configured()) {
        ui_show_error("未配置 DeepSeek API Key");
        return false;
    }

    s_cancel = false;
    net_cancel_reset();
    s_generation++;
    s_busy = true;

    BaseType_t ret = xTaskCreatePinnedToCore(vision_task, "vision_ai", 10240,
                                             (void *)(uintptr_t)s_generation,
                                             4, NULL, tskNO_AFFINITY);
    if (ret != pdPASS) {
        s_busy = false;
        ui_show_error("无法启动识图任务");
        return false;
    }

    return true;
}

bool voice_assistant_ocr(void)
{
    if (s_busy || s_recording) {
        return false;
    }

    const ai_settings_t *settings = ai_settings_get();
    if (settings == NULL || !settings->ocr) {
        return false;
    }

    if (!deepseek_voice_configured()) {
        ui_show_error("未配置 DeepSeek API Key");
        return false;
    }

    s_cancel = false;
    net_cancel_reset();
    s_generation++;
    s_busy = true;

    BaseType_t ret = xTaskCreatePinnedToCore(ocr_task, "ocr_ai", 10240,
                                             (void *)(uintptr_t)s_generation,
                                             4, NULL, tskNO_AFFINITY);
    if (ret != pdPASS) {
        s_busy = false;
        ui_show_error("无法启动 OCR 任务");
        return false;
    }

    return true;
}
