#include "ai_client.h"

#include <stdarg.h>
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
#include "ai_settings.h"
#include "net_cancel.h"
#include "time_app.h"
#include "wifi_app.h"

static const char *TAG = "ai";

#define AI_HISTORY_TURNS   3
#define AI_HISTORY_SIZE    512
#define AI_RESPONSE_SIZE   32768
#define AI_STREAM_SIZE     4096
#define AI_ANSWER_SCRATCH  3073
#define AI_HISTORY_BUDGET  0x1882
#define AI_REQUEST_SLACK   0x1080

#define AI_SSE_BUFFER_SIZE 1024

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    bool stream;
    char *answer;
    size_t answer_len;
    size_t answer_size;
    ai_stream_cb_t on_text;
    void *ctx;
    char sse[AI_SSE_BUFFER_SIZE];
    size_t sse_len;
} ai_request_t;

static bool extract_content(const char *json, char *out, size_t out_size);

static char s_hist_q[AI_HISTORY_TURNS][AI_HISTORY_SIZE];
static char s_hist_a[AI_HISTORY_TURNS][AI_HISTORY_SIZE];
static int s_hist_count = 0;
static int s_hist_next = 0;
static char s_file_id[128];

static void append_stream_text(ai_request_t *req, const char *text)
{
    size_t n = strlen(text);
    if (n == 0 || req->answer == NULL || req->answer_size == 0) {
        return;
    }

    size_t remaining = (req->answer_size > req->answer_len + 1)
                           ? req->answer_size - req->answer_len - 1
                           : 0;
    if (remaining > n) {
        remaining = n;
    }

    if (remaining > 0) {
        memcpy(req->answer + req->answer_len, text, remaining);
        req->answer_len += remaining;
        req->answer[req->answer_len] = '\0';
    }

    if (req->on_text != NULL) {
        req->on_text(text, req->ctx);
    }
}

static void process_sse_line(ai_request_t *req, const char *line)
{
    while (*line == ' ' || *line == '\t') {
        line++;
    }

    if (strncmp(line, "data:", 5) != 0) {
        return;
    }

    line += 5;
    while (*line == ' ') {
        line++;
    }

    if (strncmp(line, "[DONE]", 6) == 0) {
        return;
    }

    char text[512];
    if (extract_content(line, text, sizeof(text))) {
        append_stream_text(req, text);
    }
}

static void process_sse_data(ai_request_t *req)
{
    size_t start = 0;

    for (size_t i = 0; i < req->sse_len; i++) {
        if (req->sse[i] != '\n') {
            continue;
        }

        size_t len = i - start;
        if (i != start) {
            if (req->sse[i - 1] == '\r') {
                len--;
            }
        }
        if (len > 0x3FF) {
            len = 0x3FF;
        }

        char line[AI_SSE_BUFFER_SIZE];
        memcpy(line, req->sse + start, len);
        line[len] = '\0';
        process_sse_line(req, line);

        start = i + 1;
    }

    if (start != 0) {
        req->sse_len -= start;
        if (req->sse_len != 0) {
            memmove(req->sse, req->sse + start, req->sse_len);
        }
    }

    if (req->sse_len > AI_SSE_BUFFER_SIZE - 2) {
        req->sse_len = 0;
    }
}

static esp_err_t ai_http_event_handler(esp_http_client_event_t *evt)
{
    ai_request_t *req = evt->user_data;

    if (evt->event_id == HTTP_EVENT_ON_DATA && req != NULL && evt->data_len > 0) {
        if (req->stream) {
            size_t space = (AI_SSE_BUFFER_SIZE - 1) - req->sse_len;
            size_t copy = ((size_t)evt->data_len < space) ? (size_t)evt->data_len : space;
            if (copy > 0) {
                memcpy(req->sse + req->sse_len, evt->data, copy);
                req->sse_len += copy;
                process_sse_data(req);
            }
        } else {
            size_t remaining = (req->cap > req->len + 1)
                                   ? req->cap - req->len - 1
                                   : 0;
            size_t copy = ((size_t)evt->data_len < remaining) ? (size_t)evt->data_len : remaining;
            if (copy > 0) {
                memcpy(req->buf + req->len, evt->data, copy);
                req->len += copy;
                req->buf[req->len] = '\0';
            }
        }
    }

    return ESP_OK;
}

static size_t utf8_encode(uint32_t cp, char *out)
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

static void set_error(char *dst, size_t dst_size, const char *msg)
{
    if (dst == NULL || dst_size == 0) {
        return;
    }
    strncpy(dst, msg, dst_size - 1);
    dst[dst_size - 1] = '\0';
}

static bool extract_content(const char *json, char *out, size_t out_size)
{
    const char *p = strstr(json, "\"content\"");
    if (p == NULL) {
        return false;
    }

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

            if (cp >= 0xD800 && cp <= 0xDBFF &&
                p[6] == '\\' && p[7] == 'u') {
                int g0 = hex_val(p[8]);
                int g1 = hex_val(p[9]);
                int g2 = hex_val(p[10]);
                int g3 = hex_val(p[11]);
                if (g0 >= 0 && g1 >= 0 && g2 >= 0 && g3 >= 0) {
                    uint32_t cp2 = ((uint32_t)g0 << 12) | ((uint32_t)g1 << 8) |
                                   ((uint32_t)g2 << 4) | (uint32_t)g3;
                    if (cp2 >= 0xDC00 && cp2 <= 0xDFFF) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (cp2 - 0xDC00);
                        p += 12;
                    } else {
                        p += 6;
                    }
                } else {
                    p += 6;
                }
            } else {
                p += 6;
            }

            {
                char tmp[4];
                size_t n = utf8_encode(cp, tmp);
                if (len + n < out_size) {
                    memcpy(out + len, tmp, n);
                    len += n;
                }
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

static bool append(char **buf, size_t *left, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(*buf, *left, fmt, ap);
    va_end(ap);

    if (n < 0) {
        return false;
    }
    if ((size_t)n >= *left) {
        return false;
    }

    *buf += n;
    *left -= n;
    return true;
}

static esp_err_t ai_client_ask_internal(const char *question, char *answer,
                                        size_t answer_size, bool stream,
                                        ai_stream_cb_t on_text, void *ctx)
{
    if (question == NULL || answer == NULL || answer_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    answer[0] = '\0';

    const ai_settings_t *settings = ai_settings_get();

    bool use_file = settings->file_input && s_file_id[0] != '\0';

    if (wifi_app_is_connected()) {
        time_app_wait_sync(3000);
    }

    char reminder[80];
    bool reminder_ok = time_app_get_reminder(reminder, sizeof(reminder));

    size_t qlen = strlen(question);
    size_t qesc_size = qlen * 6 + 1;
    size_t history_size = qesc_size + AI_REQUEST_SLACK +
                          (size_t)s_hist_count * AI_HISTORY_BUDGET;

    char *escaped = heap_caps_malloc(qesc_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char *scratch = heap_caps_malloc(AI_ANSWER_SCRATCH, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char *history = heap_caps_malloc(history_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    size_t response_size = stream ? AI_STREAM_SIZE : AI_RESPONSE_SIZE;

    ai_request_t req;
    memset(&req, 0, sizeof(req));
    req.buf = heap_caps_malloc(response_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    req.cap = response_size;
    req.stream = stream;
    req.answer = answer;
    req.answer_size = answer_size;
    req.on_text = on_text;
    req.ctx = ctx;

    if (escaped == NULL || scratch == NULL || history == NULL || req.buf == NULL) {
        free(escaped);
        free(scratch);
        free(history);
        free(req.buf);
        set_error(answer, answer_size, "内存不足，无法发起 AI 请求");
        return ESP_ERR_NO_MEM;
    }

    escaped[0] = '\0';
    json_escape(question, escaped, qesc_size);

    char *out = history;
    size_t left = history_size;
    history[0] = '\0';

    bool ok = append(&out, &left,
                     "{\"model\":\"deepseek-flash\",\"thinking\":{\"type\":\"disabled\"},");

    if (ok && settings->web_search) {
        ok = append(&out, &left, ",\"tools\":[{\"type\":\"deepseek_web_search\"}],");
    }

    if (!ok) {
        goto failed;
    }

    ok = append(&out, &left,
                "\"messages\":[{\"role\":\"system\",\"content\":\""
                "你是一个运行在 ESP32-S3 上的中文 AI 助手，已连接互联网并具备联网搜索能力。"
                "遇到天气、新闻、价格、赛事等实时信息时，必须使用联网搜索工具查询，"
                "不要回答无法联网或纯靠幻觉。播放今天、明天等相对日期时，"
                "以 latest_reminder 中的日期为准；优先采用最新发布的结果。"
                "回答要简洁、准确，尽量控制在 150 个汉字以内。\"}");

    if (!ok) {
        goto failed;
    }

    for (int i = 0; i < s_hist_count; i++) {
        int idx = (s_hist_count < AI_HISTORY_TURNS)
                      ? i
                      : (s_hist_next + i) % AI_HISTORY_TURNS;

        json_escape(s_hist_q[idx], scratch, AI_ANSWER_SCRATCH);
        ok = append(&out, &left,
                    ",{\"role\":\"user\",\"content\":\"%s\"}", scratch);
        if (!ok) {
            goto failed;
        }

        json_escape(s_hist_a[idx], scratch, AI_ANSWER_SCRATCH);
        ok = append(&out, &left,
                    ",{\"role\":\"assistant\",\"content\":\"%s\"}", scratch);
        if (!ok) {
            goto failed;
        }
    }

    if (reminder_ok && ok) {
        ok = append(&out, &left,
                    ",{\"role\":\"latest_reminder\",\"content\":\"%s\"}", reminder);
    }

    if (!ok) {
        goto failed;
    }

    if (use_file) {
        ok = append(&out, &left,
                    ",{\"role\":\"user\",\"content\":[{\"type\":\"file\",\"file_id\":\"%s\"},"
                    "{\"type\":\"text\",\"text\":\"%s\"}]}],\"stream\":%s,\"max_tokens\":800}",
                    s_file_id, escaped, stream ? "true" : "false");
    } else {
        ok = append(&out, &left,
                    ",{\"role\":\"user\",\"content\":\"%s\"}],\"stream\":%s,\"max_tokens\":800}",
                    escaped, stream ? "true" : "false");
    }

    if (!ok) {
        goto failed;
    }

    esp_http_client_config_t config = {0};
    config.url = AI_CHAT_URL;
    config.timeout_ms = 90000;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    config.buffer_size = 2048;
    config.buffer_size_tx = 2048;
    config.user_data = &req;
    config.event_handler = ai_http_event_handler;

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        free(escaped);
        free(scratch);
        free(history);
        free(req.buf);
        set_error(answer, answer_size, "无法创建 HTTP 客户端");
        return ESP_FAIL;
    }

    esp_http_client_set_header(client, "Authorization", "Bearer " AI_API_KEY);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_post_field(client, history, strlen(history));

    net_cancel_set_handle(client);

    ESP_LOGI(TAG,
             "POST %s (%u bytes, %d history turns, web=%d, file=%d, reminder=%d)\n",
             AI_CHAT_URL, (unsigned)strlen(history), s_hist_count,
             settings->web_search, use_file, reminder_ok);

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    net_cancel_clear_handle(client);

    if (net_cancel_requested()) {
        esp_http_client_cleanup(client);
        free(escaped);
        free(scratch);
        free(history);
        free(req.buf);
        set_error(answer, answer_size, "请求已取消");
        return ESP_ERR_INVALID_STATE;
    }

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "HTTP request failed: %s\n", esp_err_to_name(err));
        set_error(answer, answer_size, "AI 网络请求失败，请检查 WiFi 连接");
        esp_http_client_cleanup(client);
        free(escaped);
        free(scratch);
        free(history);
        free(req.buf);
        return err;
    }

    if (status != 200) {
        ESP_LOGE(TAG, "DeepSeek HTTP status %d: %.200s\n", status, req.buf);

        char message[96];
        snprintf(message, sizeof(message),
                 "AI 服务返回错误 HTTP %d，请检查 API Key", status);
        set_error(answer, answer_size, message);

        esp_http_client_cleanup(client);
        free(escaped);
        free(scratch);
        free(history);
        free(req.buf);
        return ESP_FAIL;
    }

    bool search_used = strstr(req.buf, "\"server_tool_use\"") != NULL;
    ESP_LOGI(TAG, "response %u bytes, search_used=%d\n",
             (unsigned)req.len, search_used);

    bool content_ok;
    if (stream) {
        content_ok = answer[0] != '\0';
    } else {
        content_ok = extract_content(req.buf, answer, answer_size);
    }

    if (!content_ok) {
        ESP_LOGE(TAG, "Failed to parse response: %.200s\n", req.buf);
        set_error(answer, answer_size, "AI 返回内容解析失败");
    } else {
        ESP_LOGI(TAG, "AI answer (%u bytes): %.120s\n",
                 (unsigned)strlen(answer), answer);
    }

    strncpy(s_hist_q[s_hist_next], question, AI_HISTORY_SIZE - 1);
    s_hist_q[s_hist_next][AI_HISTORY_SIZE - 1] = '\0';

    strncpy(s_hist_a[s_hist_next], answer, AI_HISTORY_SIZE - 1);
    s_hist_a[s_hist_next][AI_HISTORY_SIZE - 1] = '\0';

    s_hist_next = (s_hist_next + 1) % AI_HISTORY_TURNS;
    if (s_hist_count < AI_HISTORY_TURNS) {
        s_hist_count++;
    }

    esp_http_client_cleanup(client);
    free(escaped);
    free(scratch);
    free(history);
    free(req.buf);

    return content_ok ? ESP_OK : ESP_FAIL;

failed:
    free(escaped);
    free(scratch);
    free(history);
    free(req.buf);
    set_error(answer, answer_size, "请求内容过长");
    return ESP_ERR_INVALID_SIZE;
}

void ai_client_clear_history(void)
{
    s_hist_count = 0;
    s_hist_next = 0;
}

void ai_client_set_file_id(const char *file_id)
{
    if (file_id == NULL) {
        s_file_id[0] = '\0';
        return;
    }

    strncpy(s_file_id, file_id, sizeof(s_file_id) - 1);
    s_file_id[sizeof(s_file_id) - 1] = '\0';
}

const char *ai_client_get_file_id(void)
{
    return s_file_id;
}

esp_err_t ai_client_ask(const char *question, char *answer, size_t answer_size)
{
    return ai_client_ask_internal(question, answer, answer_size, false, NULL, NULL);
}

esp_err_t ai_client_ask_stream(const char *question, char *answer, size_t answer_size,
                               ai_stream_cb_t on_text, void *ctx)
{
    return ai_client_ask_internal(question, answer, answer_size, true, on_text, ctx);
}
