#include "time_app.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_sntp.h"

static const char *TAG = "time_app";

static const char *WEEKDAYS[7] = {
    "星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六",
};

static TickType_t s_last_sync_wait = 0;

static void sync_cb(struct timeval *tv)
{
    (void)tv;
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    ESP_LOGI(TAG, "SNTP synced: %04d-%02d-%02d %02d:%02d:%02d\n",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec);
}

void time_app_init(void)
{
    setenv("TZ", "CST-8", 1);
    tzset();

    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    sntp_set_time_sync_notification_cb(sync_cb);
    esp_sntp_setservername(0, "ntp.aliyun.com");
    esp_sntp_setservername(1, "cn.pool.ntp.org");
    esp_sntp_setservername(2, "pool.ntp.org");
    esp_sntp_init();
    ESP_LOGI(TAG, "SNTP started\n");
}

bool time_app_is_synced(void)
{
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    return tm.tm_year > 123;  // later than 2023
}

bool time_app_wait_sync(uint32_t timeout_ms)
{
    if (time_app_is_synced()) {
        return true;
    }

    TickType_t start = xTaskGetTickCount();

    // Do not block on every call when SNTP is unavailable (e.g. no WiFi).
    if (s_last_sync_wait != 0) {
        TickType_t since = start - s_last_sync_wait;
        if (since <= 46859) {
            return false;
        }
    }
    s_last_sync_wait = start;

    TickType_t timeout_ticks = pdMS_TO_TICKS(timeout_ms);
    while ((xTaskGetTickCount() - start) < timeout_ticks) {
        if (time_app_is_synced()) {
            return true;
        }
        vTaskDelay(10);
    }

    return time_app_is_synced();
}

bool time_app_get_reminder(char *buf, size_t size)
{
    if (buf == NULL || size == 0) {
        return false;
    }
    buf[0] = '\0';

    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    if (tm.tm_year <= 123) {
        return false;
    }

    snprintf(buf, size, "%04d-%02d-%02d,%s,宁波,App,中文",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, WEEKDAYS[tm.tm_wday]);
    return true;
}
