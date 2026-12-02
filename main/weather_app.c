#include "weather_app.h"

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"

#include "lcd.h"
#include "ui.h"
#include "wifi_app.h"

static const char *TAG = "weather";

#define WEATHER_URL \
    "https://api.open-meteo.com/v1/forecast?latitude=29.8683&longitude=121.5440" \
    "&current=temperature_2m,relative_humidity_2m,apparent_temperature," \
    "weather_code,wind_speed_10m" \
    "&daily=weather_code,temperature_2m_max,temperature_2m_min," \
    "precipitation_probability_max&timezone=Asia%2FShanghai&forecast_days=1"

#define WEATHER_RESPONSE_SIZE 8192
#define WEATHER_RESULT_SIZE   1024

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} weather_response_t;

static SemaphoreHandle_t s_request = NULL;

static esp_err_t weather_http_event(esp_http_client_event_t *evt)
{
    weather_response_t *resp = evt->user_data;
    if (evt->event_id == HTTP_EVENT_ON_DATA && resp != NULL && evt->data_len > 0) {
        size_t remaining = (resp->cap > resp->len + 1)
                               ? resp->cap - resp->len - 1
                               : 0;
        size_t copy = (evt->data_len < remaining) ? (size_t)evt->data_len : remaining;
        if (copy > 0) {
            memcpy(resp->buf + resp->len, evt->data, copy);
            resp->len += copy;
            resp->buf[resp->len] = '\0';
        }
    }
    return ESP_OK;
}

static bool find_number(const char *json, const char *key, double *out)
{
    const char *p = strstr(json, key);
    if (p == NULL) {
        return false;
    }

    p += strlen(key);
    while (*p == ' ' || *p == '\t') {
        p++;
    }

    char *end = NULL;
    double value = strtod(p, &end);
    if (end == p) {
        return false;
    }

    *out = value;
    return true;
}

static const char *weather_code_text(int code)
{
    switch (code) {
    case 0:
        return "晴";
    case 1:
        return "大部分晴";
    case 2:
        return "多云";
    case 3:
        return "阴天";
    case 45:
    case 48:
        return "有雾";
    case 51:
    case 53:
    case 55:
        return "毛毛雨";
    case 56:
    case 57:
        return "冻毛毛雨";
    case 61:
        return "小雨";
    case 63:
        return "中雨";
    case 65:
        return "大雨";
    case 66:
    case 67:
        return "冻雨";
    case 71:
    case 73:
    case 75:
        return "下雪";
    case 77:
        return "雪粒";
    case 80:
    case 81:
    case 82:
        return "阵雨";
    case 85:
    case 86:
        return "阵雪";
    case 95:
        return "雷阵雨";
    case 96:
    case 99:
        return "雷暴伴冰雹";
    default:
        return "未知";
    }
}

static bool fetch_weather(char *out, size_t out_size)
{
    weather_response_t resp = {
        .buf = heap_caps_malloc(WEATHER_RESPONSE_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT),
        .len = 0,
        .cap = WEATHER_RESPONSE_SIZE,
    };

    if (resp.buf == NULL) {
        snprintf(out, out_size, "内存不足，无法查询天气");
        return false;
    }

    resp.buf[0] = '\0';

    esp_http_client_config_t config = {
        .url = WEATHER_URL,
        .timeout_ms = 30000,
        .event_handler = weather_http_event,
        .buffer_size = 2048,
        .user_data = &resp,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        free(resp.buf);
        snprintf(out, out_size, "无法创建天气请求");
        return false;
    }

    esp_http_client_set_header(client, "Accept-Encoding", "identity");

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    if (err != ESP_OK || status != 200) {
        ESP_LOGE(TAG, "weather request failed: %s HTTP %d\n",
                 esp_err_to_name(err), status);
        snprintf(out, out_size, "天气服务请求失败 (HTTP %d)\n请检查 WiFi", status);
        esp_http_client_cleanup(client);
        free(resp.buf);
        return false;
    }

    double temp = 0.0;
    double apparent = 0.0;
    double wind = 0.0;
    double temp_max = 0.0;
    double temp_min = 0.0;
    double precip = 0.0;
    double humidity = 0.0;
    double weather_code = 0.0;

    const char *current = strstr(resp.buf, "\"current\":");
    const char *daily = strstr(resp.buf, "\"daily\":");

    bool found = false;
    if (current != NULL) {
        if (find_number(current, "\"temperature_2m\":", &temp) &&
            find_number(current, "\"apparent_temperature\":", &apparent) &&
            find_number(current, "\"relative_humidity_2m\":", &humidity) &&
            find_number(current, "\"weather_code\":", &weather_code) &&
            find_number(current, "\"wind_speed_10m\":", &wind)) {
            found = true;
        }
    }

    if (daily != NULL) {
        find_number(daily, "\"temperature_2m_max\":[", &temp_max);
        find_number(daily, "\"temperature_2m_min\":[", &temp_min);
        find_number(daily, "\"precipitation_probability_max\":[", &precip);
    }

    if (!found) {
        ESP_LOGW(TAG, "parse failed, response: %.400s\n", resp.buf);
        snprintf(out, out_size, "天气数据解析失败");
        esp_http_client_cleanup(client);
        free(resp.buf);
        return false;
    }

    snprintf(out, out_size,
             "宁波 · 今日天气\n"
             "天气状况  %s\n"
             "当前温度   %.1f 度\n"
             "体感温度   %.1f 度\n"
             "最高 / 最低  %.1f / %.1f 度\n"
             "相对湿度   %d %%\n"
             "风速        %.1f km/h\n"
             "降水概率   %d %%",
             weather_code_text((int)weather_code), temp, apparent,
             temp_max, temp_min, (int)humidity, wind, (int)precip);

    esp_http_client_cleanup(client);
    free(resp.buf);

    return true;
}

static void weather_task(void *arg)
{
    (void)arg;

    char *buf = heap_caps_malloc(WEATHER_RESULT_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    while (1) {
        xSemaphoreTake(s_request, portMAX_DELAY);

        if (!wifi_app_is_connected()) {
            ui_weather_show_error("WiFi 未连接，无法查询天气");
            continue;
        }

        if (buf == NULL) {
            ui_weather_show_error("内存不足");
            continue;
        }

        ui_weather_show_loading();
        if (fetch_weather(buf, WEATHER_RESULT_SIZE)) {
            ESP_LOGI(TAG, "%s\n", buf);
            ui_weather_show_result(buf);
        } else {
            ESP_LOGW(TAG, "%s\n", buf);
            ui_weather_show_error(buf);
        }
    }
}

void weather_app_init(void)
{
    s_request = xSemaphoreCreateBinary();
    assert(s_request);

    xTaskCreatePinnedToCore(weather_task, "weather", 8192, NULL, 3, NULL, 0);
}

void weather_app_request(void)
{
    if (s_request != NULL) {
        xSemaphoreGive(s_request);
    }
}
