#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_spiffs.h"
#include "ai_client.h"
#include "ai_config.h"
#include "ai_settings.h"
#include "lcd.h"
#include "ui.h"
#include "file_upload.h"
#include "ota_app.h"

static const char *TAG = "file_upload";
#define UPLOAD_PATH "/spiffs/upload.bin"
#define UPLOAD_MAX (3 * 1024 * 1024)
#define FILE_API_URL "https://api.deepseek.com/files"
#define FILE_BOUNDARY "----ESP32FILE"
#define FILE_RESP_MAX 4096

static httpd_handle_t s_server = NULL;
static volatile bool s_uploading = false;

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} upload_resp_t;

static const char *UPLOAD_HTML =
    "<!doctype html><html><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>ESP32 AI 文件上传</title>"
    "<style>body{font-family:sans-serif;background:#0b1220;color:#e8f0ff;"
    "margin:0;padding:24px}main{max-width:520px;margin:auto}h1{font-size:22px;"
    "color:#00e5ff}button{background:#1e5aa8;color:#fff;border:0;border-radius:8px;"
    "padding:10px 18px;font-size:16px}input{display:block;margin:16px 0;color:#fff}"
    "p{color:#8a9ab8;line-height:1.5}</style></head><body><main>"
    "<h1>ESP32 AI 文件输入</h1>"
    "<p>选择 PDF、Word、PPT 或图片。上传完成后会自动解析，"
    "然后回到 AI 助手直接提问。</p>"
    "<input id=\"f\" type=\"file\">"
    "<button onclick=\"up()\">上传并解析</button>"
    "<p><a style=\"color:#00e5ff\" href=\"/photo.jpg\">"
    "查看最近一次拍照识图/OCR 的原图</a></p>"
    "<p id=\"s\"></p></main><script>"
    "async function up(){const f=document.getElementById('f').files[0];"
    "const s=document.getElementById('s');if(!f){s.textContent='请选择文件';return;}"
    "s.textContent='上传中...';try{const r=await fetch('/upload',{method:'POST',body:f});"
    "s.textContent=await r.text();}catch(e){s.textContent='上传失败: '+e;}}"
    "</script></body></html>";

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static size_t utf8_put(uint32_t cp, char *out)
{
    if (cp < 0x80) { out[0] = (char)cp; return 1; }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

static bool json_get_string(const char *json, const char *key, char *out, size_t out_size)
{
    const char *p = strstr(json, key);
    if (p == NULL) return false;
    p += strlen(key);
    p = strchr(p, ':');
    if (p == NULL) return false;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != '"') return false;
    p++;

    size_t o = 0;
    while (*p && *p != '"' && o + 5 < out_size) {
        if (*p != '\\') {
            out[o++] = *p++;
            continue;
        }
        p++;
        switch (*p) {
        case '"':  out[o++] = '"';  p++; break;
        case '\\': out[o++] = '\\'; p++; break;
        case '/':  out[o++] = '/';  p++; break;
        case 'n':  out[o++] = '\n'; p++; break;
        case 'r':  out[o++] = '\r'; p++; break;
        case 't':  out[o++] = '\t'; p++; break;
        case 'u': {
            p++;
            int h0 = hex_val(p[0]), h1 = hex_val(p[1]);
            int h2 = hex_val(p[2]), h3 = hex_val(p[3]);
            if (h0 < 0 || h1 < 0 || h2 < 0 || h3 < 0) { p++; break; }
            uint32_t cp = (uint32_t)((h0 << 12) | (h1 << 8) | (h2 << 4) | h3);
            p += 4;
            char tmp[4];
            size_t n = utf8_put(cp, tmp);
            if (o + n < out_size) {
                memcpy(out + o, tmp, n);
                o += n;
            }
            break;
        }
        default:
            out[o++] = *p++;
            break;
        }
    }
    out[o] = '\0';
    return o > 0;
}

static void set_ai_status(const char *text, uint32_t color)
{
    if (lvgl_lock(-1)) {
        ui_ai_set_status(text, color);
        lvgl_unlock();
    }
}

static esp_err_t http_event(esp_http_client_event_t *evt)
{
    upload_resp_t *r = (upload_resp_t *)evt->user_data;

    if (evt->event_id == HTTP_EVENT_ON_CONNECTED) {
        if (r != NULL) {
            r->len = 0;
            if (r->buf != NULL) r->buf[0] = '\0';
        }
    } else if (evt->event_id == HTTP_EVENT_ON_DATA && r != NULL &&
               r->buf != NULL && evt->data_len > 0) {
        size_t space = (r->len < r->cap - 1) ? (r->cap - 1 - r->len) : 0;
        size_t n = (size_t)evt->data_len < space ? (size_t)evt->data_len : space;
        if (n > 0) {
            memcpy(r->buf + r->len, evt->data, n);
            r->len += n;
            r->buf[r->len] = '\0';
        }
    }
    return ESP_OK;
}

static esp_err_t upload_to_deepseek(const uint8_t *file, size_t file_len,
                                    char *file_id, size_t file_id_size)
{
    const char *prefix =
        "--" FILE_BOUNDARY "\r\n"
        "Content-Disposition: form-data; name=\"purpose\"\r\n\r\n"
        "text_recognition\r\n"
        "--" FILE_BOUNDARY "\r\n"
        "Content-Disposition: form-data; name=\"file\"; filename=\"upload.bin\"\r\n"
        "Content-Type: application/octet-stream\r\n\r\n";
    const char *suffix = "\r\n--" FILE_BOUNDARY "--\r\n";
    const size_t prefix_len = strlen(prefix);
    const size_t suffix_len = strlen(suffix);
    const size_t body_len = prefix_len + file_len + suffix_len;

    uint8_t *body = heap_caps_malloc(body_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char *resp_buf = heap_caps_malloc(FILE_RESP_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (body == NULL || resp_buf == NULL) {
        free(body);
        free(resp_buf);
        return ESP_ERR_NO_MEM;
    }

    upload_resp_t resp = {.buf = resp_buf, .len = 0, .cap = FILE_RESP_MAX};
    resp_buf[0] = '\0';

    memcpy(body, prefix, prefix_len);
    memcpy(body + prefix_len, file, file_len);
    memcpy(body + prefix_len + file_len, suffix, suffix_len);

    esp_http_client_config_t cfg = {
        .url = FILE_API_URL,
        .method = HTTP_METHOD_POST,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 150000,
        .event_handler = http_event,
        .user_data = &resp,
        .buffer_size = 4096,
        .buffer_size_tx = 4096,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        free(body);
        free(resp_buf);
        return ESP_FAIL;
    }

    esp_http_client_set_header(client, "Authorization", "Bearer " AI_API_KEY);
    esp_http_client_set_header(client, "Content-Type",
                                "multipart/form-data; boundary=" FILE_BOUNDARY);
    esp_http_client_set_post_field(client, (const char *)body, (int)body_len);

    ESP_LOGI(TAG, "Uploading %u bytes to Files API", (unsigned)file_len);
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    free(body);

    if (err != ESP_OK || status != 200) {
        ESP_LOGE(TAG, "Files API failed: %s HTTP %d: %.200s",
                 esp_err_to_name(err), status, resp.buf);
        free(resp_buf);
        return ESP_FAIL;
    }

    bool ok = json_get_string(resp.buf, "\"id\"", file_id, file_id_size);
    if (!ok) {
        ESP_LOGE(TAG, "Files API parse failed: %.200s", resp.buf);
    }
    free(resp_buf);
    return ok ? ESP_OK : ESP_FAIL;
}

static void upload_task(void *arg)
{
    struct stat st;
    if (stat(UPLOAD_PATH, &st) != 0 || st.st_size <= 0) {
        set_ai_status("FILE ERR", 0xFF5252);
        s_uploading = false;
        vTaskDelete(NULL);
        return;
    }

    size_t file_len = (size_t)st.st_size;
    uint8_t *file = heap_caps_malloc(file_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (file == NULL) {
        set_ai_status("NO MEM", 0xFF5252);
        s_uploading = false;
        vTaskDelete(NULL);
        return;
    }

    FILE *f = fopen(UPLOAD_PATH, "rb");
    if (f == NULL || fread(file, 1, file_len, f) != file_len) {
        if (f != NULL) fclose(f);
        free(file);
        set_ai_status("FILE ERR", 0xFF5252);
        s_uploading = false;
        vTaskDelete(NULL);
        return;
    }
    fclose(f);

    set_ai_status("PARSING...", 0xFFC107);
    char file_id[128] = "";
    esp_err_t err = upload_to_deepseek(file, file_len, file_id, sizeof(file_id));
    free(file);

    if (err == ESP_OK && file_id[0] != '\0') {
        ai_client_set_file_id(file_id);
        ESP_LOGI(TAG, "File ready: %s", file_id);
        set_ai_status("FILE READY", 0x00FF9C);
    } else {
        set_ai_status("FILE FAIL", 0xFF5252);
    }

    s_uploading = false;
    vTaskDelete(NULL);
}

static esp_err_t index_get_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, UPLOAD_HTML, HTTPD_RESP_USE_STRLEN);
}


static esp_err_t photo_get_handler(httpd_req_t *req)
{
    FILE *f = fopen("/spiffs/last_photo.jpg", "rb");
    if (f == NULL) {
        httpd_resp_set_status(req, "404 Not Found");
        return httpd_resp_sendstr(req, "还没有拍照识图/OCR 照片。");
    }

    httpd_resp_set_type(req, "image/jpeg");
    char buf[1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        if (httpd_resp_send_chunk(req, buf, n) != ESP_OK) {
            fclose(f);
            return ESP_FAIL;
        }
    }
    fclose(f);
    return httpd_resp_send_chunk(req, NULL, 0);
}

static esp_err_t upload_post_handler(httpd_req_t *req)
{
    if (!ai_settings_get()->file_input) {
        httpd_resp_set_status(req, "403 Forbidden");
        return httpd_resp_sendstr(req, "请先在设备 AI 设置中开启文件输入。");
    }
    if (s_uploading) {
        httpd_resp_set_status(req, "429 Too Many Requests");
        return httpd_resp_sendstr(req, "已有文件正在解析，请稍后再试。");
    }
    if (req->content_len <= 0 || req->content_len > UPLOAD_MAX) {
        httpd_resp_set_status(req, "413 Payload Too Large");
        return httpd_resp_sendstr(req, "文件需小于 3 MiB。");
    }

    s_uploading = true;
    FILE *f = fopen(UPLOAD_PATH, "wb");
    if (f == NULL) {
        s_uploading = false;
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "无法保存文件。");
    }

    char buf[4096];
    size_t received = 0;
    int remaining = req->content_len;
    while (remaining > 0) {
        size_t want = (size_t)remaining < sizeof(buf) ? (size_t)remaining : sizeof(buf);
        int n = httpd_req_recv(req, buf, want);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (n <= 0) {
            break;
        }
        if (fwrite(buf, 1, (size_t)n, f) != (size_t)n) {
            break;
        }
        received += (size_t)n;
        remaining -= n;
    }
    fclose(f);

    if (remaining != 0 || received != (size_t)req->content_len) {
        s_uploading = false;
        remove(UPLOAD_PATH);
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "文件上传不完整，请重试。");
    }

    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_sendstr(req, "上传完成，设备正在解析文件，请稍后回到 AI 助手提问。");

    if (xTaskCreate(upload_task, "file_parse", 10240, NULL, 4, NULL) != pdPASS) {
        s_uploading = false;
        set_ai_status("FILE ERR", 0xFF5252);
    }
    return ESP_OK;
}

void file_upload_init(void)
{
    esp_vfs_spiffs_conf_t conf = {
        .base_path = "/spiffs",
        .partition_label = "storage",
        .max_files = 4,
        .format_if_mount_failed = true,
    };
    esp_err_t err = esp_vfs_spiffs_register(&conf);
    if (err != ESP_OK) {
        /* Keep going: the OTA page lives on the same web server and does not
         * need SPIFFS.  File upload will simply fail until the mount works. */
        ESP_LOGE(TAG, "SPIFFS mount failed: %s (file upload disabled)", esp_err_to_name(err));
    }

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 80;
    config.stack_size = 8192;
    config.lru_purge_enable = true;
    /* OTA uploads write ~4 MB through this socket; the default 5 s recv
     * timeout is tight when the radio is busy with flash writes. */
    config.recv_wait_timeout = 15;
    config.send_wait_timeout = 15;

    if (httpd_start(&s_server, &config) != ESP_OK) {
        ESP_LOGE(TAG, "HTTP server start failed");
        return;
    }

    httpd_uri_t index_uri = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = index_get_handler,
        .user_ctx = NULL,
    };
    httpd_uri_t upload_uri = {
        .uri = "/upload",
        .method = HTTP_POST,
        .handler = upload_post_handler,
        .user_ctx = NULL,
    };
    httpd_uri_t photo_uri = {
        .uri = "/photo.jpg",
        .method = HTTP_GET,
        .handler = photo_get_handler,
        .user_ctx = NULL,
    };
    httpd_register_uri_handler(s_server, &index_uri);
    httpd_register_uri_handler(s_server, &upload_uri);
    httpd_register_uri_handler(s_server, &photo_uri);
    ota_app_register_http(s_server);
    ESP_LOGI(TAG, "Upload server ready on port 80");
}
