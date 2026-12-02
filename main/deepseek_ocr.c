#include "deepseek_ocr.h"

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
#include "net_cancel.h"

static const char *TAG = "ocr";

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} http_response_t;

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

static void clean_text(char *text)
{
    char *src = text;
    char *dst = text;

    while (*src) {
        if (src[0] == '<' && (uint8_t)src[1] == 0xEF &&
            (uint8_t)src[2] == 0xBD && (uint8_t)src[3] == 0x9C) {
            char *end = strstr(src + 4, "＞");
            if (end != NULL) {
                src = end + 4;
                continue;
            }
        }

        if (src[0] == '<' && src[1] == '|') {
            char *end = strstr(src + 2, "|>");
            if (end != NULL) {
                src = end + 2;
                continue;
            }
        }

        if (src[0] == '[' && src[1] == '[') {
            char *end = strstr(src + 2, "]]");
            if (end != NULL) {
                src = end + 2;
                continue;
            }
        }

        *dst++ = *src++;
    }

    *dst = '\0';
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

            // Combine a UTF-16 surrogate pair (\uD83D\uDE00 -> U+1F600).
            if (cp >= 0xD800 && cp <= 0xDBFF &&
                p[6] == '\\' && p[7] == 'u') {
                int l0 = hex_val(p[8]);
                int l1 = hex_val(p[9]);
                int l2 = hex_val(p[10]);
                int l3 = hex_val(p[11]);
                if (l0 >= 0 && l1 >= 0 && l2 >= 0 && l3 >= 0) {
                    uint32_t lo = ((uint32_t)l0 << 12) | ((uint32_t)l1 << 8) |
                                  ((uint32_t)l2 << 4) | (uint32_t)l3;
                    if (lo >= 0xDC00 && lo <= 0xDFFF) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        p += 6;
                    }
                }
            }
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

static void truncate_utf8(char *text, size_t size)
{
    size_t len = strlen(text);
    if (len < size) {
        return;
    }

    size--;
    while (size > 0 && ((uint8_t)text[size] & 0xC0) == 0x80) {
        size--;
    }
    text[size] = '\0';
}

esp_err_t deepseek_ocr_image(const uint8_t *image, size_t image_len,
                             char *text, size_t text_size)
{
    if (text == NULL || text_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    text[0] = '\0';

    if (image == NULL || image_len <= 99) {
        snprintf(text, text_size, "图片数据无效");
        return ESP_ERR_INVALID_ARG;
    }

    static const char *header1 =
        "------ESP32OCR\r\n"
        "Content-Disposition: form-data; name=\"purpose\"\r\n\r\n"
        "text_recognition\r\n";
    static const char *header2 =
        "------ESP32OCR\r\n"
        "Content-Disposition: form-data; name=\"file\"; filename=\"photo.jpg\"\r\n"
        "Content-Type: image/jpeg\r\n\r\n";
    static const char *trailer = "\r\n------ESP32OCR--\r\n";

    size_t h1_len = strlen(header1);
    size_t h2_len = strlen(header2);
    size_t trailer_len = strlen(trailer);
    size_t body_size = h1_len + h2_len + image_len + trailer_len;

    uint8_t *body = heap_caps_malloc(body_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char *resp = heap_caps_malloc(65536, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (body == NULL || resp == NULL) {
        free(body);
        free(resp);
        snprintf(text, text_size, "内存不足，无法进行 OCR");
        return ESP_ERR_NO_MEM;
    }

    memcpy(body, header1, h1_len);
    memcpy(body + h1_len, header2, h2_len);
    memcpy(body + h1_len + h2_len, image, image_len);
    memcpy(body + h1_len + h2_len + image_len, trailer, trailer_len);

    http_response_t response = {
        .buf = resp,
        .len = 0,
        .cap = 65536,
    };
    resp[0] = '\0';

    esp_http_client_config_t config = {0};
    config.url = AI_OCR_URL;
    config.method = HTTP_METHOD_POST;
    config.timeout_ms = 150000;
    config.event_handler = http_event;
    config.buffer_size = 4096;
    config.user_data = &response;
    config.crt_bundle_attach = esp_crt_bundle_attach;

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        free(body);
        free(resp);
        snprintf(text, text_size, "无法创建 OCR 请求");
        return ESP_FAIL;
    }

    esp_http_client_set_header(client, "Authorization", "Bearer " AI_API_KEY);
    esp_http_client_set_header(client, "Content-Type",
                                "multipart/form-data; boundary=----ESP32OCR");
    esp_http_client_set_post_field(client, (const char *)body, body_size);

    net_cancel_set_handle(client);

    ESP_LOGI(TAG, "POST OCR (%u image bytes)\n", (unsigned)image_len);

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    net_cancel_clear_handle(client);
    esp_http_client_cleanup(client);
    free(body);

    if (net_cancel_requested()) {
        snprintf(text, text_size, "OCR 已取消");
        free(resp);
        return ESP_ERR_INVALID_STATE;
    }

    if (err != ESP_OK || status != 200) {
        ESP_LOGE(TAG, "OCR failed: %s HTTP %d: %.200s\n",
                 esp_err_to_name(err), status, resp);
        snprintf(text, text_size, "OCR 失败 (HTTP %d)", status);
        free(resp);
        return ESP_FAIL;
    }

    if (strstr(resp, "\"error\"") != NULL) {
        char message[128];
        strcpy(message, "OCR 服务错误");
        json_get_string(resp, "\"message\"", message, sizeof(message));
        ESP_LOGE(TAG, "OCR error: %s\n", message);
        snprintf(text, text_size, "%s", message);
        free(resp);
        return ESP_FAIL;
    }

    if (!json_get_string(resp, "\"text\"", text, text_size)) {
        ESP_LOGE(TAG, "OCR parse failed: %.300s\n", resp);
        snprintf(text, text_size, "OCR 结果解析失败");
        free(resp);
        return ESP_FAIL;
    }

    clean_text(text);

    char *p = text;
    while (*p == '\n' || *p == '\r' || *p == ' ' || *p == '\t') {
        p++;
    }
    if (p != text) {
        memmove(text, p, strlen(p) + 1);
    }

    truncate_utf8(text, text_size);

    ESP_LOGI(TAG, "OCR text (%u bytes): %.120s\n",
             (unsigned)strlen(text), text);
    free(resp);

    return text[0] ? ESP_OK : ESP_FAIL;
}
