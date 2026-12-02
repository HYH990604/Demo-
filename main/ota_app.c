#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_partition.h"
#include "esp_http_server.h"
#include "ota_app.h"
#include "ota_cloud.h"

static const char *TAG = "ota";

#define OTA_CHUNK 4096
/* Yield to the WiFi driver every 64 KB so TCP does not stall while the
 * flash cache is disabled during writes. */
#define OTA_YIELD_EVERY 16

static esp_ota_handle_t s_handle = 0;
static const esp_partition_t *s_target = NULL;
static size_t s_total = 0;
static size_t s_written = 0;
static int s_last_pct = -1;
static volatile bool s_busy = false;
static ota_app_progress_cb_t s_progress_cb = NULL;

/* ------------------------------- Web page -------------------------------- */

static const char *OTA_HTML_HEAD =
    "<!doctype html><html><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>ESP32 系统升级</title><style>"
    "body{font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',sans-serif;"
    "background:#0b1220;color:#e8f0ff;margin:0;padding:24px}"
    "main{max-width:520px;margin:auto}"
    "h1{font-size:22px;color:#00e5ff;margin:0 0 8px}"
    ".meta{color:#8a9ab8;font-size:14px;margin-bottom:18px}"
    ".meta b{color:#e8f0ff;font-weight:600}"
    "input{display:block;margin:16px 0;color:#fff;width:100%}"
    "button{background:#1e5aa8;color:#fff;border:0;border-radius:8px;"
    "padding:10px 18px;font-size:16px;cursor:pointer}"
    "button:disabled{background:#2b3550;color:#7b8aa6;cursor:default}"
    "#bar{height:10px;background:#16233d;border-radius:5px;overflow:hidden;margin:18px 0}"
    "#fill{display:block;height:100%;width:0;background:linear-gradient(90deg,#00e5ff,#2e8bff);"
    "transition:width .2s}"
    "#s{color:#8a9ab8;line-height:1.6;font-size:14px}"
    "a{color:#00e5ff}"
    "</style></head><body><main><h1>ESP32 系统升级</h1>"
    "<div class=\"meta\">当前版本 <b>";

static const char *OTA_HTML_MID = "</b> · 运行分区 <b>";

static const char *OTA_HTML_TAIL =
    "</b></div>"
    "<div class=\"meta\">云端升级地址（指向 manifest.json，留空则恢复默认）</div>"
    "<input id=\"cu\" type=\"text\" value=\"";

static const char *OTA_HTML_AFTER_URL =
    "\" placeholder=\"https://cdn.example.com/esp32-cam/manifest.json\">"
    "<button onclick=\"saveUrl()\">保存地址</button>"
    "<button onclick=\"chk()\">立即检查云端更新</button>"
    "<p id=\"us\" style=\"font-size:13px;min-height:18px;margin:8px 0 0\"></p>"
    "<hr style=\"border:0;border-top:1px solid #22314d;margin:20px 0\">"
    "<p id=\"s\">局域网升级：选择 build/esp32_cam_video.bin 上传，"
    "设备会自动重启并运行新固件。</p>"
    "<input id=\"f\" type=\"file\" accept=\".bin,application/octet-stream\">"
    "<button id=\"b\" onclick=\"up()\">开始升级</button>"
    "<div id=\"bar\"><i id=\"fill\"></i></div>"
    "<p style=\"font-size:13px\">升级期间请勿断电。若新固件启动失败，"
    "引导程序会自动回滚到当前版本。<br><a href=\"/\">返回文件上传页</a></p>"
    "</main><script>"
    "function saveUrl(){var v=document.getElementById('cu').value.trim();"
    "var s=document.getElementById('us');"
    "if(!v){s.textContent='地址不能为空';return;}"
    "var x=new XMLHttpRequest();x.open('POST','/ota/url');"
    "x.setRequestHeader('Content-Type','text/plain');"
    "x.onload=function(){s.textContent=x.status===200?'已保存：'+x.responseText:'保存失败';};"
    "x.onerror=function(){s.textContent='保存失败';};x.send(v);}"
    "function chk(){var s=document.getElementById('us');"
    "var x=new XMLHttpRequest();x.open('POST','/ota/check');"
    "x.onload=function(){s.textContent=x.responseText;};"
    "x.onerror=function(){s.textContent='设备可能正在重启，等 10 秒后再看屏幕版本号';};"
    "x.send('');}"
    "function up(){var f=document.getElementById('f').files[0];"
    "var s=document.getElementById('s'),b=document.getElementById('b'),"
    "fill=document.getElementById('fill');"
    "if(!f){s.textContent='请先选择固件文件';return;}"
    "if(!confirm('确认升级固件：'+f.name+' ('+(f.size/1048576).toFixed(2)+' MB)？'))return;"
    "var x=new XMLHttpRequest();x.open('POST','/ota/upload');"
    "b.disabled=true;"
    "x.upload.onprogress=function(e){if(e.lengthComputable){"
    "var p=Math.round(e.loaded*100/e.total);fill.style.width=p+'%';"
    "s.textContent='上传中 '+p+'%（设备正在写入 flash，请勿断电）';}};"
    "x.onload=function(){fill.style.width='100%';s.textContent=x.responseText;"
    "if(x.status!==200){b.disabled=false;}};"
    "x.onerror=function(){s.textContent='上传失败，请检查 WiFi 连接后重试';b.disabled=false;};"
    "x.send(f);}"
    "</script></body></html>";

static esp_err_t ota_page_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_sendstr_chunk(req, OTA_HTML_HEAD);
    httpd_resp_sendstr_chunk(req, ota_app_version());
    httpd_resp_sendstr_chunk(req, OTA_HTML_MID);
    httpd_resp_sendstr_chunk(req, ota_app_partition_name());
    httpd_resp_sendstr_chunk(req, OTA_HTML_TAIL);
    httpd_resp_sendstr_chunk(req, ota_cloud_url());
    httpd_resp_sendstr_chunk(req, OTA_HTML_AFTER_URL);
    return httpd_resp_sendstr_chunk(req, NULL);
}

/* 保存云端 manifest 地址，省得为了换个服务器地址重新编译烧录。 */
static esp_err_t ota_url_post(httpd_req_t *req)
{
    char buf[260];
    int total = req->content_len;
    if (total < 0 || total >= (int)sizeof(buf)) {
        httpd_resp_set_status(req, "413 Payload Too Large");
        return httpd_resp_sendstr(req, "地址过长");
    }

    buf[0] = '\0';
    if (total > 0) {
        int n = httpd_req_recv(req, buf, total);
        if (n <= 0) {
            httpd_resp_set_status(req, "500 Internal Server Error");
            return httpd_resp_sendstr(req, "读取请求失败");
        }
        buf[n] = '\0';
    }

    char *p = buf;
    while (*p == ' ' || *p == '\r' || *p == '\n') {
        p++;
    }
    char *end = p + strlen(p);
    while (end > p && (end[-1] == ' ' || end[-1] == '\r' || end[-1] == '\n')) {
        *--end = '\0';
    }

    esp_err_t err = ota_cloud_set_url(p);
    if (err != ESP_OK) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "写入 NVS 失败");
    }

    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_sendstr(req, ota_cloud_url());
}

/* 从网页/脚本触发一次云端检查，便于不开屏幕也能升级。 */
static esp_err_t ota_check_post(httpd_req_t *req)
{
    esp_err_t err = ota_cloud_check_async();
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    if (err == ESP_OK) {
        return httpd_resp_sendstr(req, "已开始检查云端版本，进度看设备屏幕或串口日志");
    }
    if (err == ESP_ERR_INVALID_STATE) {
        return httpd_resp_sendstr(req, "已有升级任务在进行");
    }
    httpd_resp_set_status(req, "500 Internal Server Error");
    return httpd_resp_sendstr(req, "无法启动检查任务");
}

/* --------------------------- Streaming upgrade --------------------------- */

esp_err_t ota_app_begin(size_t image_size)
{
    if (s_busy) {
        return ESP_ERR_INVALID_STATE;
    }
    s_target = esp_ota_get_next_update_partition(NULL);
    if (s_target == NULL) {
        ESP_LOGE(TAG, "no OTA slot available");
        return ESP_ERR_NOT_FOUND;
    }
    if (image_size == 0 || image_size > s_target->size) {
        ESP_LOGE(TAG, "image too large: %u > %u", (unsigned)image_size,
                 (unsigned)s_target->size);
        return ESP_ERR_INVALID_SIZE;
    }

    esp_err_t err = esp_ota_begin(s_target, image_size, &s_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
        s_handle = 0;
        s_target = NULL;
        return err;
    }

    s_total = image_size;
    s_written = 0;
    s_last_pct = -1;
    s_busy = true;
    if (s_progress_cb != NULL) {
        s_progress_cb(0);
    }
    ESP_LOGI(TAG, "upgrade started: %u bytes -> %s", (unsigned)image_size, s_target->label);
    return ESP_OK;
}

esp_err_t ota_app_write(const void *data, size_t len)
{
    if (!s_busy || s_handle == 0) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = esp_ota_write(s_handle, data, len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "flash write failed at %u: %s", (unsigned)s_written,
                 esp_err_to_name(err));
        return err;
    }

    s_written += len;
    int pct = s_total > 0 ? (int)((uint64_t)s_written * 100 / s_total) : 0;
    if (pct > 100) {
        pct = 100;
    }
    if (pct != s_last_pct) {
        s_last_pct = pct;
        if (s_progress_cb != NULL) {
            s_progress_cb(pct);
        }
    }
    return ESP_OK;
}

esp_err_t ota_app_end(void)
{
    if (!s_busy || s_handle == 0) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_ota_handle_t handle = s_handle;
    s_handle = 0;

    esp_err_t err = esp_ota_end(handle);
    if (err != ESP_OK) {
        s_busy = false;
        ESP_LOGE(TAG, "image validation failed: %s", esp_err_to_name(err));
        return err;
    }

    err = esp_ota_set_boot_partition(s_target);
    s_busy = false;
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "set boot partition failed: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "upgrade ok: %u bytes, next boot from %s", (unsigned)s_written,
             s_target->label);
    return ESP_OK;
}

void ota_app_abort(void)
{
    if (s_handle != 0) {
        esp_ota_abort(s_handle);
        s_handle = 0;
    }
    s_busy = false;
    s_total = 0;
    s_written = 0;
    s_last_pct = -1;
    s_target = NULL;
}

bool ota_app_busy(void)
{
    return s_busy;
}

void ota_app_set_progress_cb(ota_app_progress_cb_t cb)
{
    s_progress_cb = cb;
}

static void reboot_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(1200));
    esp_restart();
}

void ota_app_request_reboot(void)
{
    if (xTaskCreate(reboot_task, "ota_reboot", 2048, NULL, 3, NULL) != pdPASS) {
        vTaskDelay(pdMS_TO_TICKS(1200));
        esp_restart();
    }
}

static esp_err_t ota_upload_post(httpd_req_t *req)
{
    if (s_busy) {
        httpd_resp_set_status(req, "429 Too Many Requests");
        return httpd_resp_sendstr(req, "已经有升级任务在进行。");
    }

    int total = req->content_len;
    if (total <= 0) {
        httpd_resp_set_status(req, "411 Length Required");
        return httpd_resp_sendstr(req, "缺少固件长度信息，请重新选择文件上传。");
    }

    esp_err_t err = ota_app_begin((size_t)total);
    if (err == ESP_ERR_INVALID_SIZE) {
        httpd_resp_set_status(req, "413 Payload Too Large");
        return httpd_resp_sendstr(req, "固件超过 OTA 分区大小（4 MB）。");
    }
    if (err != ESP_OK) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "无法开始升级，请查看串口日志。");
    }

    char *buf = malloc(OTA_CHUNK);
    if (buf == NULL) {
        ota_app_abort();
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "内存不足。");
    }

    int remaining = total;
    int chunks = 0;
    while (remaining > 0) {
        size_t want = (size_t)remaining < OTA_CHUNK ? (size_t)remaining : OTA_CHUNK;
        int n = httpd_req_recv(req, buf, want);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (n <= 0) {
            err = ESP_FAIL;
            break;
        }
        err = ota_app_write(buf, (size_t)n);
        if (err != ESP_OK) {
            break;
        }
        remaining -= n;
        if (++chunks % OTA_YIELD_EVERY == 0) {
            vTaskDelay(1);
        }
    }
    free(buf);

    if (err != ESP_OK || remaining != 0) {
        ota_app_abort();
        ESP_LOGE(TAG, "upload interrupted, %d bytes missing", remaining);
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "固件接收不完整，升级已取消，设备仍在运行旧固件。");
    }

    err = ota_app_end();
    if (err != ESP_OK) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "固件校验失败（选错 bin 了？），设备仍在运行旧固件。");
    }

    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_sendstr(req, "升级成功，设备正在重启，约 10 秒后重新连接。");
    vTaskDelay(pdMS_TO_TICKS(300));
    ota_app_request_reboot();
    return ESP_OK;
}

esp_err_t ota_app_register_http(httpd_handle_t server)
{
    if (server == NULL) {
        ESP_LOGW(TAG, "http server not ready, /ota unavailable");
        return ESP_ERR_INVALID_ARG;
    }

    httpd_uri_t page_uri = {
        .uri = "/ota",
        .method = HTTP_GET,
        .handler = ota_page_get,
        .user_ctx = NULL,
    };
    httpd_uri_t upload_uri = {
        .uri = "/ota/upload",
        .method = HTTP_POST,
        .handler = ota_upload_post,
        .user_ctx = NULL,
    };
    httpd_uri_t url_uri = {
        .uri = "/ota/url",
        .method = HTTP_POST,
        .handler = ota_url_post,
        .user_ctx = NULL,
    };
    httpd_uri_t check_uri = {
        .uri = "/ota/check",
        .method = HTTP_POST,
        .handler = ota_check_post,
        .user_ctx = NULL,
    };

    esp_err_t err = httpd_register_uri_handler(server, &page_uri);
    if (err != ESP_OK && err != ESP_ERR_HTTPD_HANDLER_EXISTS) {
        ESP_LOGE(TAG, "register /ota failed: %s", esp_err_to_name(err));
        return err;
    }
    err = httpd_register_uri_handler(server, &upload_uri);
    if (err != ESP_OK && err != ESP_ERR_HTTPD_HANDLER_EXISTS) {
        ESP_LOGE(TAG, "register /ota/upload failed: %s", esp_err_to_name(err));
        return err;
    }
    err = httpd_register_uri_handler(server, &url_uri);
    if (err != ESP_OK && err != ESP_ERR_HTTPD_HANDLER_EXISTS) {
        ESP_LOGE(TAG, "register /ota/url failed: %s", esp_err_to_name(err));
        return err;
    }
    err = httpd_register_uri_handler(server, &check_uri);
    if (err != ESP_OK && err != ESP_ERR_HTTPD_HANDLER_EXISTS) {
        ESP_LOGE(TAG, "register /ota/check failed: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "OTA web page ready at http://<device-ip>/ota");
    return ESP_OK;
}

/* ------------------------------- Lifecycle ------------------------------- */

void ota_app_init(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    ESP_LOGI(TAG, "running %s (%s), next slot %s", running ? running->label : "?",
             ota_app_version(), next ? next->label : "none");
}

const char *ota_app_version(void)
{
    const esp_app_desc_t *desc = esp_app_get_description();
    return (desc != NULL && desc->version[0] != '\0') ? desc->version : "unknown";
}

const char *ota_app_partition_name(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    return running != NULL ? running->label : "-";
}

void ota_app_confirm_boot(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (running == NULL) {
        return;
    }

    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(running, &state) != ESP_OK) {
        return;
    }

    if (state == ESP_OTA_IMG_PENDING_VERIFY) {
        esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "first boot on %s: image marked valid, rollback cancelled",
                     running->label);
        } else {
            ESP_LOGE(TAG, "mark valid failed: %s", esp_err_to_name(err));
        }
    }
}
