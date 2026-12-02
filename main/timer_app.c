#include "timer_app.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "audio_app.h"
#include "lcd.h"
#include "ui.h"

static const char *TAG = "timer_app";

static TaskHandle_t s_task = NULL;
static volatile bool s_active = false;
static volatile TickType_t s_deadline = 0;
static char s_label[80];

static void timer_task(void *arg)
{
    (void)arg;
    while (1) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        while (s_active) {
            TickType_t now = xTaskGetTickCount();
            int32_t remaining = (int32_t)(s_deadline - now);
            if (remaining > 0) {
                ulTaskNotifyTake(pdTRUE, remaining);
                continue;
            }

            char label[80];
            strncpy(label, s_label, sizeof(label) - 1);
            label[sizeof(label) - 1] = '\0';
            s_active = false;

            ESP_LOGI(TAG, "timer expired: %s\n", label);
            audio_app_beep();

            if (lvgl_lock(-1)) {
                ui_ai_show_answer(label);
                ui_ai_set_status("TIMER", 0x00FFC107);
                lvgl_unlock();
            }
            break;
        }
    }
}

void timer_app_init(void)
{
    if (s_task == NULL) {
        xTaskCreatePinnedToCore(timer_task, "timer", 4096, NULL, 4, &s_task, tskNO_AFFINITY);
    }
}

bool timer_app_start(uint32_t seconds, const char *label)
{
    if (seconds == 0) {
        return false;
    }
    timer_app_init();
    if (s_task == NULL) {
        return false;
    }
    if (label == NULL) {
        label = "";
    }

    snprintf(s_label, sizeof(s_label), "定时时间到：%s", label);

    TickType_t now = xTaskGetTickCount();
    s_deadline = now + pdMS_TO_TICKS(seconds * 1000);
    s_active = true;

    xTaskNotify(s_task, 0, eIncrement);
    return true;
}

void timer_app_cancel(void)
{
    s_active = false;
    if (s_task != NULL) {
        xTaskNotify(s_task, 0, eIncrement);
    }
}

bool timer_app_is_active(void)
{
    return s_active;
}
