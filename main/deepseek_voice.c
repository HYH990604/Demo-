#include "deepseek_voice.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"

#include "esp_crt_bundle.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"

#include "ai_config.h"
#include "audio_app.h"
#include "net_cancel.h"
#include "text_sanitize.h"

static const char *TAG = "deepseek_voice";

#define TTS_SAMPLE_RATE 24000
#define ASR_MAX_TEXT    4000

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} http_response_t;

typedef struct {
    bool started;
    bool error;
    bool has_pending;
    uint8_t pending;
    char error_text[128];
} tts_state_t;

static size_t utf8_put(uint32_t cp, char *out)
{
    if (cp <= 0x7F) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp <= 0x7FF) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp <= 0xFFFF) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | ((cp >> 18) & 0x07));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}

static void json_escape(const char *src, char *dst, size_t dst_size)
{
    size_t out = 0;
    if (dst_size == 0) {
        return;
    }

    for (const char *p = src; *p && out + 8 < dst_size; p++) {
        unsigned char c = (unsigned char)*p;
        switch (c) {
        case '\"':
            dst[out++] = '\\';
            dst[out++] = '\"';
            break;
        case '\\':
            dst[out++] = '\\';
            dst[out++] = '\\';
            break;
        case '\n':
            dst[out++] = '\\';
            dst[out++] = 'n';
            break;
        case '\r':
            dst[out++] = '\\';
            dst[out++] = 'r';
            break;
        case '\t':
            dst[out++] = '\\';
            dst[out++] = 't';
            break;
        default:
            if (c < 0x20) {
                int n = snprintf(dst + out, dst_size - out, "\\u%04x", c);
                if (n > 0) {
                    out += n;
                }
            } else {
                dst[out++] = (char)c;
            }
            break;
        }
    }
    dst[out] = '\0';
}

static void wav_header(uint8_t *h, uint32_t data_bytes, uint32_t sample_rate)
{
    memcpy(h + 0, "RIFF", 4);
    put_le32(h + 4, data_bytes + 36);
    memcpy(h + 8, "WAVEfmt ", 8);
    put_le32(h + 16, 16);
    put_le16(h + 20, 1);
    put_le16(h + 22, 1);
    put_le32(h + 24, sample_rate);
    put_le32(h + 28, sample_rate * 2);
    put_le16(h + 32, 2);
    put_le16(h + 34, 16);
    memcpy(h + 36, "data", 4);
    put_le32(h + 40, data_bytes);
}

static esp_err_t http_event(esp_http_client_event_t *evt)
{
    http_response_t *r = evt->user_data;
    if (evt->event_id == HTTP_EVENT_ON_DATA && r != NULL && evt->data_len > 0) {
        size_t remaining = (r->cap > r->len + 1) ? r->cap - r->len - 1 : 0;
        size_t copy = ((size_t)evt->data_len < remaining) ? (size_t)evt->data_len : remaining;
        if (copy > 0) {
            memcpy(r->buf + r->len, evt->data, copy);
            r->len += copy;
            r->buf[r->len] = '\0';
        }
    }
    return ESP_OK;
}

static void tts_capture_error(tts_state_t *state, const char *data, size_t len)
{
    char *dst = state->error_text;
    size_t used = strlen(dst);
    if (used >= sizeof(state->error_text) - 1) {
        return;
    }
    size_t room = sizeof(state->error_text) - 1 - used;
    if (room > len) {
        room = len;
    }
    memcpy(dst + used, data, room);
    state->error_text[sizeof(state->error_text) - 1] = '\0';
}

static esp_err_t http_request(const char *url, const char *content_type,
                              const char *body, int body_len,
                              http_response_t *resp, int *status)
{
    esp_http_client_config_t config = {0};
    config.url = url;
    config.method = HTTP_METHOD_POST;
    config.timeout_ms = 60000;
    config.buffer_size = 4096;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    config.user_data = resp;
    config.event_handler = http_event;

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        return ESP_FAIL;
    }

    esp_http_client_set_header(client, "Authorization", "Bearer " AI_API_KEY);
    esp_http_client_set_header(client, "Content-Type", content_type);
    esp_http_client_set_post_field(client, body, body_len);

    net_cancel_set_handle(client);
    esp_err_t err = esp_http_client_perform(client);
    if (status != NULL) {
        *status = esp_http_client_get_status_code(client);
    }
    net_cancel_clear_handle(client);
    esp_http_client_cleanup(client);

    return err;
}

static bool json_get_string(const char *json, const char *key, char *out, size_t out_size)
{
    const char *p = strstr(json, key);
    if (p == NULL) {
        return false;
    }

    p += strlen(key);
    p = strchr(p, ':');
    if (p == NULL) {
        return false;
    }

    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        p++;
    }

    if (*p != '\"') {
        return false;
    }
    p++;

    size_t len = 0;
    while (*p && *p != '\"' && len + 5 < out_size) {
        if (*p != '\\') {
            out[len++] = *p++;
            continue;
        }

        char esc = p[1];
        switch (esc) {
        case '\"':
            out[len++] = '\"';
            p += 2;
            break;
        case '\\':
            out[len++] = '\\';
            p += 2;
            break;
        case '/':
            out[len++] = '/';
            p += 2;
            break;
        case 'b':
            out[len++] = '\b';
            p += 2;
            break;
        case 'f':
            out[len++] = '\f';
            p += 2;
            break;
        case 'n':
            out[len++] = '\n';
            p += 2;
            break;
        case 'r':
            out[len++] = '\r';
            p += 2;
            break;
        case 't':
            out[len++] = '\t';
            p += 2;
            break;
        case 'u': {
            int h0 = hex_val(p[2]);
            int h1 = hex_val(p[3]);
            int h2 = hex_val(p[4]);
            int h3 = hex_val(p[5]);
            if (h0 < 0 || h1 < 0 || h2 < 0 || h3 < 0) {
                p += 3;
                break;
            }

            uint32_t cp = ((uint32_t)h0 << 12) | ((uint32_t)h1 << 8) |
                          ((uint32_t)h2 << 4) | (uint32_t)h3;
            p += 6;

            char tmp[4];
            size_t n = utf8_put(cp, tmp);
            if (len + n < out_size) {
                memcpy(out + len, tmp, n);
                len += n;
            }
            break;
        }
        default:
            out[len++] = esc;
            p += 2;
            break;
        }
    }

    out[len] = '\0';
    return len != 0;
}

static esp_err_t tts_event(esp_http_client_event_t *evt)
{
    tts_state_t *state = evt->user_data;
    if (state == NULL || evt->event_id != HTTP_EVENT_ON_DATA) {
        return ESP_OK;
    }

    const uint8_t *data = evt->data;
    size_t len = (size_t)evt->data_len;
    if (data == NULL || len == 0) {
        return ESP_OK;
    }

    if (evt->client != NULL) {
        if (esp_http_client_get_status_code(evt->client) != 200) {
            tts_capture_error(state, (const char *)data, len);
            return ESP_OK;
        }
    }

    if (state->has_pending && len > 0) {
        char pair[2];
        pair[0] = (char)state->pending;
        pair[1] = (char)data[0];
        if (!audio_app_stream_write((const int16_t *)pair, 1)) {
            state->error = true;
            return ESP_OK;
        }
        state->started = true;
        state->has_pending = false;
        data++;
        len--;
    }

    size_t samples = len / 2;
    while (samples > 0) {
        size_t chunk = samples > 256 ? 256 : samples;
        int16_t buf[256];
        memcpy(buf, data, chunk * 2);
        if (!audio_app_stream_write(buf, chunk)) {
            state->error = true;
            return ESP_OK;
        }
        state->started = true;
        data += chunk * 2;
        samples -= chunk;
        len -= chunk * 2;
    }

    if (len & 1) {
        state->pending = data[len - 1];
        state->has_pending = true;
    }

    return ESP_OK;
}

static esp_err_t deepseek_tts_speak_raw(const char *text)
{
    if (text == NULL || text[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    if (!deepseek_voice_configured()) {
        return ESP_ERR_INVALID_STATE;
    }

    size_t len = strlen(text);
    if (len > ASR_MAX_TEXT) {
        len = ASR_MAX_TEXT;
        while (len > 0 && ((uint8_t)text[len] & 0xC0) == 0x80) {
            len--;
        }
    }

    size_t esc_size = len * 6 + 1;
    size_t json_size = len * 6 + 512;

    char *escaped = heap_caps_malloc(esc_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char *json = heap_caps_malloc(json_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (escaped == NULL || json == NULL) {
        free(escaped);
        free(json);
        return ESP_ERR_NO_MEM;
    }

    char *copy = heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (copy == NULL) {
        free(escaped);
        free(json);
        return ESP_ERR_NO_MEM;
    }

    memcpy(copy, text, len);
    copy[len] = '\0';
    json_escape(copy, escaped, esc_size);
    free(copy);

    snprintf(json, json_size,
             "{\"text\":\"%s\",\"voice_id\":\"stella\",\"format\":\"pcm\","
             "\"filter_markdown\":true}",
             escaped);

    if (!audio_app_stream_begin(TTS_SAMPLE_RATE)) {
        free(escaped);
        free(json);
        return ESP_FAIL;
    }

    tts_state_t state;
    memset(&state, 0, sizeof(state));

    esp_http_client_config_t config = {0};
    config.url = AI_TTS_URL;
    config.method = HTTP_METHOD_POST;
    config.timeout_ms = 60000;
    config.event_handler = tts_event;
    config.buffer_size = 2048;
    config.user_data = &state;
    config.crt_bundle_attach = esp_crt_bundle_attach;

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        audio_app_stream_end();
        free(escaped);
        free(json);
        return ESP_FAIL;
    }

    esp_http_client_set_header(client, "Authorization", "Bearer " AI_API_KEY);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_post_field(client, json, strlen(json));

    net_cancel_set_handle(client);
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    net_cancel_clear_handle(client);
    esp_http_client_cleanup(client);
    audio_app_stream_end();
    free(escaped);
    free(json);

    if (err != ESP_OK || status != 200 || state.error || !state.started) {
        ESP_LOGE(TAG, "TTS stream failed: %s HTTP %d, wrote=%d, err=%s\n",
                 esp_err_to_name(err), status, state.started,
                 state.error_text[0] ? state.error_text : "-");
        return ESP_FAIL;
    }

    return ESP_OK;
}

esp_err_t deepseek_asr(const int16_t *pcm, size_t samples, char *text, size_t text_size)
{
    if (text == NULL || text_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    text[0] = '\0';

    if (!deepseek_voice_configured()) {
        snprintf(text, text_size, "未配置 DeepSeek API Key");
        return ESP_ERR_INVALID_STATE;
    }

    if (pcm == NULL || samples <= 0x31F) {
        snprintf(text, text_size, "录音太短");
        return ESP_ERR_INVALID_ARG;
    }

    size_t data_bytes = samples * 2;
    size_t body_size = data_bytes + 184;

    uint8_t *body = heap_caps_malloc(body_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char *resp = heap_caps_malloc(8192, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (body == NULL || resp == NULL) {
        free(body);
        free(resp);
        snprintf(text, text_size, "内存不足");
        return ESP_ERR_NO_MEM;
    }

    static const char *header =
        "------ESP32BOUNDARY\r\n"
        "Content-Disposition: form-data; name=\"file\"; filename=\"audio.wav\"\r\n"
        "Content-Type: audio/wav\r\n\r\n";
    static const char *trailer = "\r\n------ESP32BOUNDARY--\r\n";

    memcpy(body, header, 115);
    wav_header(body + 115, (uint32_t)data_bytes, 16000);
    memcpy(body + 159, pcm, data_bytes);
    memcpy(body + 159 + data_bytes, trailer, 25);

    http_response_t response = {
        .buf = resp,
        .len = 0,
        .cap = 8192,
    };
    resp[0] = '\0';
    int status = 0;

    esp_err_t err = http_request(AI_ASR_URL,
                                 "multipart/form-data; boundary=----ESP32BOUNDARY",
                                 (const char *)body, (int)body_size,
                                 &response, &status);
    free(body);

    if (err != ESP_OK || status != 200) {
        ESP_LOGE(TAG, "ASR failed: %s HTTP %d: %.200s\n",
                 esp_err_to_name(err), status, resp);
        snprintf(text, text_size, "语音识别失败 (HTTP %d)", status);
        free(resp);
        return ESP_FAIL;
    }

    char parsed[512];
    if (!json_get_string(resp, "\"text\"", parsed, sizeof(parsed))) {
        ESP_LOGE(TAG, "ASR response: %.300s\n", resp);
        snprintf(text, text_size, "语音识别解析失败");
        free(resp);
        return ESP_FAIL;
    }

    snprintf(text, text_size, "%s", parsed);
    ESP_LOGI(TAG, "ASR: %s\n", parsed);
    free(resp);

    return ESP_OK;
}

bool deepseek_voice_configured(void)
{
    return true;
}

esp_err_t deepseek_tts_speak(const char *text)
{
    if (text == NULL || text[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    size_t clean_size = (strlen(text) + 8) * 4;
    char *clean = heap_caps_malloc(clean_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (clean == NULL) {
        return deepseek_tts_speak_raw(text);
    }

    text_sanitize(text, clean, clean_size);
    esp_err_t err = deepseek_tts_speak_raw(clean);
    free(clean);
    return err;
}
