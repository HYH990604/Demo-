#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <ctype.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "psa/crypto.h"
#include "nvs.h"

#include "ota_cloud.h"
#include "ota_config.h"
#include "ota_app.h"
#include "wifi_app.h"

static const char *TAG = "ota_cloud";

/*
 * 部分 CDN（腾讯云 COS 就是）下发的证书链里带了一张“交叉签名”的根证书，
 * 它的签发者不在 ESP-IDF 的全局证书 bundle 里。mbedtls 建链时是贪心的：
 * 它会优先用服务器送来的那张根，然后因为找不到它的上级而整条链失败，
 * 报 “No matching trusted root certificate found”。
 *
 * 兜底办法：把这张中间根编译进固件，作为 bundle 失败后的备用信任锚，
 * 让链在这一层闭合。证书 2028-01 到期，届时换新固件即可。
 */
extern const char globalsign_r3_pem_start[] asm("_binary_globalsign_r3_pem_start");

static void apply_ca(esp_http_client_config_t *cfg, bool use_builtin_ca)
{
    if (use_builtin_ca) {
        cfg->cert_pem = globalsign_r3_pem_start;
    } else {
        cfg->crt_bundle_attach = esp_crt_bundle_attach;
    }
}

/*
 * 记住“哪种信任锚能成功建链”，避免每次请求都先撞一次失败再重试。
 * 默认先试内置证书：本项目的升级源是腾讯云 COS，它下发的链正好需要这张根，
 * 这样开机第一次检查就是直连成功；换到别的 CDN 时第一次会自动回退到全局
 * bundle，之后这一轮运行期都记住回退后的结果。
 */
static volatile bool s_ca_builtin_first = true;

/* manifest 地址最多这么长，够放带签名的 CDN 链接了。 */
#define URL_MAX_LEN 256

static char s_url[URL_MAX_LEN];
static ota_cloud_status_cb_t s_status_cb = NULL;
static volatile bool s_busy = false;

/* ------------------------------- helpers --------------------------------- */

static void report(ota_cloud_state_t state, const char *msg, int percent)
{
    ESP_LOGI(TAG, "[%d] %s (%d%%)", (int)state, msg ? msg : "", percent);
    if (s_status_cb != NULL) {
        s_status_cb(state, msg, percent);
    }
}

/*
 * manifest 是很扁的 JSON，IDF 6.0 又不再自带 cJSON，所以这里手写一个
 * 只认“顶层字符串 / 数字 / 布尔”的极简取值器，够用且不引入依赖。
 */
static const char *json_value(const char *json, const char *key)
{
    char pat[40];
    int n = snprintf(pat, sizeof(pat), "\"%s\"", key);
    if (n <= 0 || (size_t)n >= sizeof(pat)) {
        return NULL;
    }
    const char *p = strstr(json, pat);
    if (p == NULL) {
        return NULL;
    }
    p += n;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        p++;
    }
    if (*p != ':') {
        return NULL;
    }
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        p++;
    }
    return p;
}

static bool json_get_string(const char *json, const char *key, char *out, size_t out_size)
{
    const char *p = json_value(json, key);
    if (p == NULL || *p != '"') {
        return false;
    }
    p++;
    size_t i = 0;
    while (*p != '\0' && *p != '"') {
        char c = *p;
        if (c == '\\' && p[1] != '\0') {
            p++;
            switch (*p) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case 'u': p += 4; c = '?'; break;  /* \uXXXX 不在 manifest 里出现 */
            default: c = *p; break;
            }
        }
        if (i + 1 >= out_size) {
            return false;
        }
        out[i++] = c;
        p++;
    }
    out[i] = '\0';
    return *p == '"';
}

static bool json_get_number(const char *json, const char *key, double *out)
{
    const char *p = json_value(json, key);
    if (p == NULL) {
        return false;
    }
    char *end = NULL;
    double v = strtod(p, &end);
    if (end == p) {
        return false;
    }
    *out = v;
    return true;
}

static bool json_get_bool(const char *json, const char *key, bool *out)
{
    const char *p = json_value(json, key);
    if (p == NULL) {
        return false;
    }
    if (strncmp(p, "true", 4) == 0) {
        *out = true;
        return true;
    }
    if (strncmp(p, "false", 5) == 0) {
        *out = false;
        return true;
    }
    return false;
}

typedef struct {
    char version[24];
    char url[URL_MAX_LEN];
    char sha256[65];
    size_t size;
    bool force;
} manifest_t;

static esp_err_t manifest_parse(const char *body, manifest_t *m)
{
    memset(m, 0, sizeof(*m));
    if (!json_get_string(body, "version", m->version, sizeof(m->version))) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (!json_get_string(body, "url", m->url, sizeof(m->url))) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (!json_get_string(body, "sha256", m->sha256, sizeof(m->sha256))) {
        m->sha256[0] = '\0';
    }
    double size = 0;
    if (json_get_number(body, "size", &size) && size > 0) {
        m->size = (size_t)size;
    }
    json_get_bool(body, "force", &m->force);
    return ESP_OK;
}/* "1.2.10" -> {1,2,10}；遇到非数字就停，允许 "1.2.3-rc1" 这种后缀。 */
static void version_parse(const char *s, int out[3])
{
    out[0] = out[1] = out[2] = 0;
    if (s == NULL) {
        return;
    }
    int idx = 0;
    const char *p = s;
    while (*p != '\0' && idx < 3) {
        while (*p != '\0' && !isdigit((unsigned char)*p)) {
            if (*p == '.' || *p == '-') {
                break;
            }
            p++;
        }
        if (*p == '.') {
            idx++;
            p++;
            continue;
        }
        if (!isdigit((unsigned char)*p)) {
            break;
        }
        long v = 0;
        while (isdigit((unsigned char)*p)) {
            v = v * 10 + (*p - '0');
            p++;
        }
        out[idx] = (int)v;
        if (*p == '.') {
            idx++;
            p++;
        } else {
            break;
        }
    }
}

/* 返回 <0 / 0 / >0，语义同 strcmp。 */
static int version_cmp(const char *a, const char *b)
{
    int va[3], vb[3];
    version_parse(a, va);
    version_parse(b, vb);
    for (int i = 0; i < 3; i++) {
        if (va[i] != vb[i]) {
            return va[i] - vb[i];
        }
    }
    return 0;
}

/* 把 manifest 里的 url 字段变成绝对地址：支持相对路径和协议相对地址。 */
static esp_err_t resolve_url(const char *base, const char *rel, char *out, size_t out_size)
{
    if (rel == NULL || rel[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    if (strncmp(rel, "http://", 7) == 0 || strncmp(rel, "https://", 8) == 0) {
        if (strlen(rel) >= out_size) {
            return ESP_ERR_INVALID_SIZE;
        }
        snprintf(out, out_size, "%s", rel);
        return ESP_OK;
    }

    /* 取 base 最后一个 '/' 之前的部分作为目录。 */
    const char *slash = strrchr(base, '/');
    if (slash == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t dir_len = (size_t)(slash - base) + 1;
    if (dir_len + strlen(rel) >= out_size) {
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(out, base, dir_len);
    snprintf(out + dir_len, out_size - dir_len, "%s", rel);
    return ESP_OK;
}

/* ------------------------------ manifest --------------------------------- */

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} fetch_ctx_t;

static esp_err_t manifest_event_cb(esp_http_client_event_t *evt)
{
    fetch_ctx_t *ctx = (fetch_ctx_t *)evt->user_data;
    if (evt->event_id == HTTP_EVENT_ON_DATA && ctx != NULL && ctx->buf != NULL) {
        /* 留一个字节给 '\0'，超长直接截断，后面的解析会报错。 */
        size_t room = ctx->cap > ctx->len + 1 ? ctx->cap - ctx->len - 1 : 0;
        size_t n = (size_t)evt->data_len < room ? (size_t)evt->data_len : room;
        if (n > 0) {
            memcpy(ctx->buf + ctx->len, evt->data, n);
            ctx->len += n;
            ctx->buf[ctx->len] = '\0';
        }
    }
    return ESP_OK;
}

static esp_err_t fetch_manifest_ex(const char *url, char *out, size_t out_size, bool use_builtin_ca)
{
    if (out_size < 2) {
        return ESP_ERR_INVALID_ARG;
    }
    out[0] = '\0';

    fetch_ctx_t ctx = {
        .buf = out,
        .len = 0,
        .cap = out_size,
    };

    esp_http_client_config_t cfg = {
        .url = url,
        .event_handler = manifest_event_cb,
        .user_data = &ctx,
        .timeout_ms = 20000,
        .buffer_size = 1024,
        .buffer_size_tx = 512,
        .disable_auto_redirect = false,
    };
    apply_ca(&cfg, use_builtin_ca);

    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (cli == NULL) {
        return ESP_ERR_NO_MEM;
    }
    esp_http_client_set_header(cli, "User-Agent", "esp32-cam-ota/1.0");
    /* 每次都拿新的 manifest，避免 CDN 缓存下发旧版本。 */
    esp_http_client_set_header(cli, "Cache-Control", "no-cache");

    esp_err_t err = esp_http_client_perform(cli);
    int status = esp_http_client_get_status_code(cli);
    esp_http_client_cleanup(cli);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "manifest request failed: %s", esp_err_to_name(err));
        return err;
    }
    if (status != 200) {
        ESP_LOGE(TAG, "manifest http status %d", status);
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (ctx.len == 0) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

static esp_err_t fetch_manifest(const char *url, char *out, size_t out_size)
{
    bool use_builtin = s_ca_builtin_first;
    esp_err_t err = fetch_manifest_ex(url, out, out_size, use_builtin);
    if (err != ESP_OK && strncmp(url, "https://", 8) == 0) {
        bool alt = !use_builtin;
        ESP_LOGW(TAG, "%s证书校验未通过，改用%s重试",
                 use_builtin ? "内置根" : "全局", alt ? "内置根证书" : "全局证书");
        err = fetch_manifest_ex(url, out, out_size, alt);
        if (err == ESP_OK) {
            s_ca_builtin_first = alt;
        }
    }
    return err;
}

/* ------------------------------ download --------------------------------- */

static esp_http_client_handle_t create_download_client(const char *url, bool use_builtin_ca)
{
    esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = 30000,
        .buffer_size = OTA_DOWNLOAD_CHUNK,
        .buffer_size_tx = 1024,
        .keep_alive_enable = false,
        .disable_auto_redirect = false,
    };
    apply_ca(&cfg, use_builtin_ca);

    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (cli != NULL) {
        esp_http_client_set_header(cli, "User-Agent", "esp32-cam-ota/1.0");
    }
    return cli;
}


static esp_err_t download_and_flash(const char *url, size_t manifest_size,
                                    const char *expect_sha, char *err_msg, size_t err_msg_size)
{
    bool use_builtin = s_ca_builtin_first;
    esp_http_client_handle_t cli = create_download_client(url, use_builtin);
    if (cli == NULL) {
        snprintf(err_msg, err_msg_size, "内存不足，无法创建下载连接");
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = esp_http_client_open(cli, 0);
    if (err != ESP_OK) {
        /* 此时还没写 flash，换另一种信任锚重试是安全的。 */
        esp_http_client_cleanup(cli);
        use_builtin = !use_builtin;
        ESP_LOGW(TAG, "下载连接失败，改用%s重试", use_builtin ? "内置根证书" : "全局证书");
        cli = create_download_client(url, use_builtin);
        if (cli == NULL) {
            snprintf(err_msg, err_msg_size, "内存不足，无法创建下载连接");
            return ESP_ERR_NO_MEM;
        }
        err = esp_http_client_open(cli, 0);
        if (err != ESP_OK) {
            snprintf(err_msg, err_msg_size, "连接固件服务器失败");
            esp_http_client_cleanup(cli);
            return err;
        }
        s_ca_builtin_first = use_builtin;
    }

    int64_t content_len = esp_http_client_fetch_headers(cli);
    int status = esp_http_client_get_status_code(cli);
    if (status != 200) {
        ESP_LOGE(TAG, "firmware http status %d", status);
        snprintf(err_msg, err_msg_size, "固件地址返回 HTTP %d", status);
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        return ESP_ERR_INVALID_RESPONSE;
    }

    size_t total = content_len > 0 ? (size_t)content_len : manifest_size;
    if (total == 0) {
        snprintf(err_msg, err_msg_size, "服务器没有给出固件长度");
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        return ESP_ERR_INVALID_SIZE;
    }
    if (manifest_size > 0 && content_len > 0 && (size_t)content_len != manifest_size) {
        ESP_LOGW(TAG, "size mismatch: manifest %u, server %u",
                 (unsigned)manifest_size, (unsigned)content_len);
    }

    err = ota_app_begin(total);
    if (err != ESP_OK) {
        snprintf(err_msg, err_msg_size,
                 err == ESP_ERR_INVALID_SIZE ? "固件超过 OTA 分区大小"
                                             : "无法初始化 OTA 写入");
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        return err;
    }

    uint8_t *buf = heap_caps_malloc(OTA_DOWNLOAD_CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        buf = malloc(OTA_DOWNLOAD_CHUNK);
    }
    if (buf == NULL) {
        ota_app_abort();
        snprintf(err_msg, err_msg_size, "内存不足，无法分配下载缓冲");
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        return ESP_ERR_NO_MEM;
    }

    psa_hash_operation_t sha = PSA_HASH_OPERATION_INIT;
    if (psa_crypto_init() != PSA_SUCCESS || psa_hash_setup(&sha, PSA_ALG_SHA_256) != PSA_SUCCESS) {
        ota_app_abort();
        snprintf(err_msg, err_msg_size, "SHA-256 初始化失败");
        esp_http_client_close(cli);
        esp_http_client_cleanup(cli);
        free(buf);
        return ESP_FAIL;
    }

    size_t written = 0;
    int chunks = 0;
    while (true) {
        int n = esp_http_client_read(cli, (char *)buf, OTA_DOWNLOAD_CHUNK);
        if (n < 0) {
            ESP_LOGE(TAG, "read failed at %u", (unsigned)written);
            err = ESP_FAIL;
            break;
        }
        if (n == 0) {
            break;
        }
        err = ota_app_write(buf, (size_t)n);
        if (err != ESP_OK) {
            break;
        }
        if (psa_hash_update(&sha, buf, (size_t)n) != PSA_SUCCESS) {
            err = ESP_FAIL;
            break;
        }
        written += (size_t)n;

        /* 每 64 KB 让出 CPU：写 flash 期间 cache 关闭，不喂狗容易触发 WDT。 */
        if (++chunks % 16 == 0) {
            vTaskDelay(1);
        }
    }

    bool complete = esp_http_client_is_complete_data_received(cli);
    esp_http_client_close(cli);
    esp_http_client_cleanup(cli);
    free(buf);

    if (err == ESP_OK && !complete) {
        ESP_LOGE(TAG, "connection closed early: %u/%u", (unsigned)written, (unsigned)total);
        err = ESP_FAIL;
    }
    if (err == ESP_OK && written != total) {
        ESP_LOGE(TAG, "short image: %u/%u", (unsigned)written, (unsigned)total);
        err = ESP_FAIL;
    }

    if (err != ESP_OK) {
        psa_hash_abort(&sha);
        ota_app_abort();
        snprintf(err_msg, err_msg_size, "固件下载中断，已取消（设备仍运行旧固件）");
        return err;
    }

    unsigned char digest[32];
    size_t digest_len = 0;
    psa_status_t sha_st = psa_hash_finish(&sha, digest, sizeof(digest), &digest_len);
    psa_hash_abort(&sha);
    if (sha_st != PSA_SUCCESS || digest_len != sizeof(digest)) {
        ota_app_abort();
        snprintf(err_msg, err_msg_size, "SHA-256 计算失败");
        return ESP_FAIL;
    }

    if (expect_sha != NULL && expect_sha[0] != '\0') {
        char hex[65];
        for (int i = 0; i < 32; i++) {
            snprintf(hex + i * 2, 3, "%02x", digest[i]);
        }
        if (strncasecmp(hex, expect_sha, 64) != 0) {
            ESP_LOGE(TAG, "sha256 mismatch: got %s want %s", hex, expect_sha);
            ota_app_abort();
            snprintf(err_msg, err_msg_size, "固件校验失败（SHA-256 不匹配），已取消");
            return ESP_ERR_INVALID_CRC;
        }
        ESP_LOGI(TAG, "sha256 ok: %s", hex);
    } else {
        ESP_LOGW(TAG, "manifest has no sha256, skipping integrity check");
    }

    report(OTA_CLOUD_VERIFYING, "固件校验通过，正在切换启动分区", 100);

    /* esp_ota_end 会再校验一次镜像头；失败说明下发的不是 app bin。 */
    err = ota_app_end();
    if (err != ESP_OK) {
        snprintf(err_msg, err_msg_size, "固件结构无效（选错 bin 或分区表不匹配）");
        return err;
    }
    return ESP_OK;
}

/* -------------------------------- flow ----------------------------------- */

static bool wait_for_wifi(uint32_t timeout_ms)
{
    uint32_t waited = 0;
    while (waited < timeout_ms) {
        wifi_app_status_t st;
        wifi_app_get_status(&st);
        if (st.connected) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(200));
        waited += 200;
    }
    return false;
}

/* TLS 校验证书有效期，系统时间停在 1970 时握手会失败，等 SNTP 对时。 */
static bool system_time_valid(void)
{
    time_t now = 0;
    time(&now);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    return (tm_now.tm_year + 1900) >= 2024;
}

static bool wait_for_valid_time(uint32_t timeout_ms)
{
    uint32_t waited = 0;
    while (waited < timeout_ms) {
        if (system_time_valid()) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(250));
        waited += 250;
    }
    return system_time_valid();
}

esp_err_t ota_cloud_run_once(bool *upgraded)
{
    if (upgraded != NULL) {
        /* 默认“没有升级”，只有真正切换了启动分区才置 true。 */
        *upgraded = false;
    }
    if (!ota_cloud_url_configured()) {
        report(OTA_CLOUD_ERROR, "未配置升级地址", -1);
        return ESP_ERR_INVALID_STATE;
    }
    if (ota_app_busy()) {
        report(OTA_CLOUD_ERROR, "已有升级任务在进行", -1);
        return ESP_ERR_INVALID_STATE;
    }
    if (!wait_for_wifi(30000)) {
        report(OTA_CLOUD_ERROR, "WiFi 未连接，无法检查更新", -1);
        return ESP_ERR_TIMEOUT;
    }

    const char *manifest_url = ota_cloud_url();
    if (strncmp(manifest_url, "https://", 8) == 0 && !wait_for_valid_time(15000)) {
        ESP_LOGW(TAG, "system time looks unset, TLS certificate check may fail");
    }

    report(OTA_CLOUD_CHECKING, "正在检查云端版本", -1);
    ESP_LOGI(TAG, "manifest: %s", manifest_url);

    char *body = malloc(OTA_MANIFEST_MAX_LEN);
    if (body == NULL) {
        report(OTA_CLOUD_ERROR, "内存不足", -1);
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = fetch_manifest(manifest_url, body, OTA_MANIFEST_MAX_LEN);
    if (err != ESP_OK) {
        free(body);
        report(OTA_CLOUD_ERROR, "无法获取版本信息，请检查网络或地址", -1);
        return err;
    }

    manifest_t man;
    esp_err_t perr = manifest_parse(body, &man);
    free(body);
    if (perr != ESP_OK) {
        report(OTA_CLOUD_ERROR, "版本信息缺少 version 或 url 字段", -1);
        return perr;
    }

    char fw_url[URL_MAX_LEN];
    err = resolve_url(manifest_url, man.url, fw_url, sizeof(fw_url));
    if (err != ESP_OK) {
        report(OTA_CLOUD_ERROR, "固件地址无效", -1);
        return err;
    }

    const char *cur_ver = ota_app_version();
    int cmp = version_cmp(man.version, cur_ver);
    ESP_LOGI(TAG, "cloud %s vs local %s -> %d", man.version, cur_ver, cmp);

    char msg[96];
    if (cmp <= 0 && !man.force) {
        snprintf(msg, sizeof(msg), "已是最新版本 v%s", cur_ver);
        /* percent 传 -1：没有下载过程，进度条保持不动，也不要触发重启。 */
        report(OTA_CLOUD_UP_TO_DATE, msg, -1);
        return ESP_OK;
    }

    snprintf(msg, sizeof(msg), "发现 v%s，开始下载", man.version);
    report(OTA_CLOUD_DOWNLOADING, msg, 0);

    char err_msg[96] = "升级失败";
    err = download_and_flash(fw_url, man.size, man.sha256, err_msg, sizeof(err_msg));
    if (err != ESP_OK) {
        report(OTA_CLOUD_ERROR, err_msg, -1);
        return err;
    }

    if (upgraded != NULL) {
        *upgraded = true;
    }

    snprintf(msg, sizeof(msg), "已升级到 v%s，即将重启", man.version);
    report(OTA_CLOUD_DONE, msg, 100);
    return ESP_OK;
}

static void ota_cloud_task(void *arg)
{
    bool upgraded = false;
    esp_err_t err = ota_cloud_run_once(&upgraded);
    if (err == ESP_OK && upgraded) {
        /* 给 UI 一点时间画完 100%，再重启。 */
        vTaskDelay(pdMS_TO_TICKS(1200));
        s_busy = false;
        ota_app_request_reboot();
        vTaskDelete(NULL);
        return;
    }
    s_busy = false;
    vTaskDelete(NULL);
}

esp_err_t ota_cloud_check_async(void)
{
    if (s_busy) {
        return ESP_ERR_INVALID_STATE;
    }
    s_busy = true;
    /* TLS 握手最吃栈，给足 10 KB；任务优先级低于语音、高于 LVGL。 */
    if (xTaskCreate(ota_cloud_task, "ota_cloud", 10240, NULL, 4, NULL) != pdPASS) {
        s_busy = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

bool ota_cloud_busy(void)
{
    return s_busy;
}

/* ------------------------------- config ---------------------------------- */

static void load_url_from_nvs(void)
{
    snprintf(s_url, sizeof(s_url), "%s", OTA_MANIFEST_URL_DEFAULT);

    nvs_handle_t nvs;
    if (nvs_open(OTA_CFG_NVS_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) {
        return;
    }
    size_t len = sizeof(s_url);
    char tmp[URL_MAX_LEN];
    if (nvs_get_str(nvs, OTA_CFG_NVS_KEY_URL, tmp, &len) == ESP_OK && tmp[0] != '\0') {
        snprintf(s_url, sizeof(s_url), "%s", tmp);
    }
    nvs_close(nvs);
}

void ota_cloud_init(void)
{
    load_url_from_nvs();
    if (ota_cloud_url_configured()) {
        ESP_LOGI(TAG, "cloud OTA enabled, manifest: %s", s_url);
    } else {
        ESP_LOGW(TAG, "cloud OTA not configured (set the URL on /ota or in ota_config.h)");
    }
}

const char *ota_cloud_url(void)
{
    return s_url;
}

esp_err_t ota_cloud_set_url(const char *url)
{
    if (url == NULL || url[0] == '\0') {
        snprintf(s_url, sizeof(s_url), "%s", OTA_MANIFEST_URL_DEFAULT);
    } else {
        if (strlen(url) >= sizeof(s_url)) {
            return ESP_ERR_INVALID_SIZE;
        }
        snprintf(s_url, sizeof(s_url), "%s", url);
    }

    nvs_handle_t nvs;
    esp_err_t err = nvs_open(OTA_CFG_NVS_NAMESPACE, NVS_READWRITE, &nvs);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_str(nvs, OTA_CFG_NVS_KEY_URL, s_url);
    if (err == ESP_OK) {
        err = nvs_commit(nvs);
    }
    nvs_close(nvs);
    ESP_LOGI(TAG, "manifest url saved: %s", s_url);
    return err;
}

bool ota_cloud_url_configured(void)
{
    return s_url[0] != '\0' && strstr(s_url, "example.com") == NULL;
}

void ota_cloud_set_status_cb(ota_cloud_status_cb_t cb)
{
    s_status_cb = cb;
}
