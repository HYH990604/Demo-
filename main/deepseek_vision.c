#include "deepseek_vision.h"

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

static const char *TAG = "vision";

#define VISION_SYSTEM_PROMPT \
    "你是一个视觉助手。请根据图片和用户问题，用流畅、准确的中文回答。"
#define VISION_DEFAULT_PROMPT \
    "请描述这张图片里的内容，并指出重要信息。"

#define VISION_JSON_FORMAT \
    "{\"model\":\"deepseek-flash\",\"thinking\":{\"type\":\"disabled\"}," \
    "\"messages\":[{\"role\":\"system\",\"content\":\"%s\"}," \
    "{\"role\":\"user\",\"content\":[{\"type\":\"text\",\"text\":\"%s\"}," \
    "{\"type\":\"image_url\",\"image_url\":{\"url\":\"data:image/jpeg;base64,%s\"," \
    "\"detail\":\"low\"}}]}],\"stream\":false,\"max_tokens\":800}"

static const char B64_TABLE[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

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

static void base64_encode(const uint8_t *in, size_t in_len, char *out)
{
    size_t i = 0;
    size_t o = 0;

    while (i + 2 < in_len) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | in[i + 2];
        out[o++] = B64_TABLE[(v >> 18) & 0x3F];
        out[o++] = B64_TABLE[(v >> 12) & 0x3F];
        out[o++] = B64_TABLE[(v >> 6) & 0x3F];
        out[o++] = B64_TABLE[v & 0x3F];
        i += 3;
    }

    if (i < in_len) {
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1 < in_len) {
            v |= (uint32_t)in[i + 1] << 8;
        }
        out[o++] = B64_TABLE[(v >> 18) & 0x3F];
        out[o++] = B64_TABLE[(v >> 12) & 0x3F];
        out[o++] = (i + 1 < in_len) ? B64_TABLE[(v >> 6) & 0x3F] : '=';
        out[o++] = '=';
    }

    out[o] = '\0';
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

static bool extract_content(const char *json, char *out, size_t out_size)
{
    return json_get_string(json, "\"content\"", out, out_size);
}

esp_err_t deepseek_vision_ask(const uint8_t *jpeg, size_t jpeg_len, const char *prompt,
                              char *answer, size_t answer_size)
{
    if (jpeg == NULL || jpeg_len == 0 || answer == NULL || answer_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    answer[0] = '\0';

    if (prompt == NULL || prompt[0] == '\0') {
        prompt = VISION_DEFAULT_PROMPT;
    }

    size_t b64_size = ((jpeg_len + 2) / 3) * 4 + 1;
    size_t esc_size = strlen(prompt) * 6 + 1;
    size_t body_size = b64_size + esc_size + 1024;
    size_t resp_size = 32768;

    char *b64 = heap_caps_malloc(b64_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char *escaped = heap_caps_malloc(esc_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char *body = heap_caps_malloc(body_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char *resp = heap_caps_malloc(resp_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    if (b64 == NULL || escaped == NULL || body == NULL || resp == NULL) {
        free(b64);
        free(escaped);
        free(body);
        free(resp);
        snprintf(answer, answer_size, "内存不足，无法识图");
        return ESP_ERR_NO_MEM;
    }

    base64_encode(jpeg, jpeg_len, b64);
    json_escape(prompt, escaped, esc_size);

    int n = snprintf(body, body_size, VISION_JSON_FORMAT,
                     VISION_SYSTEM_PROMPT, escaped, b64);
    if (n < 0 || (size_t)n >= body_size) {
        free(b64);
        free(escaped);
        free(body);
        free(resp);
        snprintf(answer, answer_size, "识图请求内容过长");
        return ESP_ERR_INVALID_SIZE;
    }

    free(b64);
    free(escaped);

    http_response_t response = {
        .buf = resp,
        .len = 0,
        .cap = resp_size,
    };
    resp[0] = '\0';

    esp_http_client_config_t config = {0};
    config.url = AI_CHAT_URL;
    config.method = HTTP_METHOD_POST;
    config.timeout_ms = 90000;
    config.event_handler = http_event;
    config.buffer_size = 4096;
    config.user_data = &response;
    config.crt_bundle_attach = esp_crt_bundle_attach;

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        free(body);
        free(resp);
        snprintf(answer, answer_size, "无法创建识图请求");
        return ESP_FAIL;
    }

    esp_http_client_set_header(client, "Authorization", "Bearer " AI_API_KEY);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_post_field(client, body, strlen(body));

    net_cancel_set_handle(client);

    ESP_LOGI(TAG, "POST vision (%u JPEG bytes, body=%u, int_free=%u, int_largest=%u)\n",
             (unsigned)jpeg_len, (unsigned)strlen(body),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    net_cancel_clear_handle(client);
    esp_http_client_cleanup(client);
    free(body);

    if (net_cancel_requested()) {
        free(resp);
        snprintf(answer, answer_size, "识图已取消");
        return ESP_ERR_INVALID_STATE;
    }

    if (err != ESP_OK || status != 200) {
        ESP_LOGE(TAG, "Vision failed: %s HTTP %d: %.200s\n",
                 esp_err_to_name(err), status, resp);
        snprintf(answer, answer_size, "识图失败 (HTTP %d)", status);
        free(resp);
        return ESP_FAIL;
    }

    if (!extract_content(resp, answer, answer_size)) {
        ESP_LOGE(TAG, "Vision parse failed: %.300s\n", resp);
        snprintf(answer, answer_size, "识图结果解析失败");
        free(resp);
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Vision answer (%u bytes): %.120s\n",
             (unsigned)strlen(answer), answer);
    free(resp);

    return ESP_OK;
}
