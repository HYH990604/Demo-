#include "ai_settings.h"

#include <stdint.h>
#include "esp_err.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "ai_settings";

#define AI_CFG_NAMESPACE "ai_cfg"
#define KEY_WEB_SEARCH   "web"
#define KEY_OCR          "ocr"
#define KEY_FILE_INPUT   "file"

// Defaults: web search on, OCR off, file upload off.
static ai_settings_t s_settings = {
    .web_search = true,
    .ocr = false,
    .file_input = false,
};

static bool read_bool(nvs_handle_t handle, const char *key, bool fallback)
{
    uint8_t value = 0;
    if (nvs_get_u8(handle, key, &value) == ESP_OK) {
        return value != 0;
    }
    return fallback;
}

void ai_settings_init(void)
{
    nvs_handle_t handle;
    if (nvs_open(AI_CFG_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
        s_settings.web_search = read_bool(handle, KEY_WEB_SEARCH, true);
        s_settings.ocr = read_bool(handle, KEY_OCR, false);
        s_settings.file_input = read_bool(handle, KEY_FILE_INPUT, false);
        nvs_close(handle);
    }

    ESP_LOGI(TAG, "web_search=%d ocr=%d file_input=%d",
             s_settings.web_search, s_settings.ocr, s_settings.file_input);
}

const ai_settings_t *ai_settings_get(void)
{
    return &s_settings;
}

void ai_settings_save(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(AI_CFG_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open failed: %s", esp_err_to_name(err));
        return;
    }

    nvs_set_u8(handle, KEY_WEB_SEARCH, s_settings.web_search ? 1 : 0);
    nvs_set_u8(handle, KEY_OCR, s_settings.ocr ? 1 : 0);
    nvs_set_u8(handle, KEY_FILE_INPUT, s_settings.file_input ? 1 : 0);
    err = nvs_commit(handle);
    nvs_close(handle);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_commit failed: %s", esp_err_to_name(err));
    }
}

void ai_settings_set_web_search(bool enabled)
{
    s_settings.web_search = enabled;
    ai_settings_save();
}

void ai_settings_set_ocr(bool enabled)
{
    s_settings.ocr = enabled;
    ai_settings_save();
}

void ai_settings_set_file_input(bool enabled)
{
    s_settings.file_input = enabled;
    ai_settings_save();
}
