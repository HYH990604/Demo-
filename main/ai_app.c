#include "ai_app.h"

#include <assert.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

#include "ai_client.h"
#include "lcd.h"
#include "ui.h"

static const char *TAG = "ai_app";

static QueueHandle_t s_question_queue = NULL;

static char *alloc_psram(size_t size)
{
    char *p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p == NULL) {
        p = malloc(size);
    }
    return p;
}

static void ai_task(void *arg)
{
    (void)arg;
    char *question = NULL;

    while (1) {
        if (xQueueReceive(s_question_queue, &question, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        ESP_LOGI(TAG, "Question: %s\n", question);

        if (lvgl_lock(-1)) {
            ui_show_ai();
            ui_ai_show_question(question);
            lvgl_unlock();
        }

        char *answer = alloc_psram(8192);
        if (answer == NULL) {
            if (lvgl_lock(-1)) {
                ui_ai_show_error("内存不足，无法处理 AI 请求");
                lvgl_unlock();
            }
            free(question);
            continue;
        }
        answer[0] = '\0';

        esp_err_t err = ai_client_ask(question, answer, 8192);

        if (lvgl_lock(-1)) {
            if (err == ESP_OK) {
                ui_ai_show_answer(answer);
            } else {
                ui_ai_show_error(answer[0] ? answer : "AI 请求失败");
            }
            lvgl_unlock();
        }

        free(answer);
        free(question);
        question = NULL;
    }
}

void ai_app_init(void)
{
    s_question_queue = xQueueCreate(1, sizeof(char *));
    assert(s_question_queue);

    xTaskCreatePinnedToCore(ai_task, "ai_task", 10240, NULL, 4, NULL, 0);
}

bool ai_app_ask(const char *question)
{
    if (s_question_queue == NULL || question == NULL || question[0] == '\0') {
        return false;
    }

    size_t len = strlen(question) + 1;
    char *copy = alloc_psram(len);
    if (copy == NULL) {
        return false;
    }

    memcpy(copy, question, len);

    if (xQueueSend(s_question_queue, &copy, 0) != pdTRUE) {
        ESP_LOGW(TAG, "AI is busy, question dropped\n");
        free(copy);
        return false;
    }

    return true;
}
