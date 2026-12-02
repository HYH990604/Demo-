#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_camera.h"
#include "nvs_flash.h"
#include "led/led.h"
#include "camera/camera.h"
#include "lcd.h"
#include "ui.h"
#include "wifi_app.h"
#include "ai_app.h"
#include "ai_settings.h"
#include "time_app.h"
#include "weather_app.h"
#include "audio_app.h"
#include "file_upload.h"
#include "timer_app.h"
#include "voice_assistant.h"
#include "ota_app.h"
#include "ota_cloud.h"

static const char *TAG = "main";

static bool camera_mode_active(void)
{
    return app_mode == APP_MODE_CAMERA ||
           app_mode == APP_MODE_VISION ||
           app_mode == APP_MODE_OCR;
}

static bool camera_shutter_mode(void)
{
    return app_mode == APP_MODE_VISION || app_mode == APP_MODE_OCR;
}

static void camera_task(void *param)
{
    bool cam_entered = false;
    while (1) {
        if (!camera_mode_active()) {
            cam_entered = false;
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        if (!cam_entered) {
            cam_entered = true;
            ESP_LOGI(TAG, "camera mode start");
        }

        if (!camera_lock(100)) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        camera_fb_t *fb = esp_camera_fb_get();
        if (fb) {
            // The user may have pressed "Back" while we were waiting for a
            // frame; do not paint another frame over the main menu.
            if (!camera_mode_active()) {
                esp_camera_fb_return(fb);
                camera_unlock();
                continue;
            }
            if (fb->width == LCD_WIDTH && fb->height == LCD_HEIGHT && fb->format == PIXFORMAT_RGB565) {
                static uint32_t frames = 0;
                if (++frames % 60 == 0) {
                    ESP_LOGI(TAG, "camera frame %ux%u len=%u", fb->width, fb->height, (unsigned)fb->len);
                }
                // The LCD SPI bus is shared with the LVGL flusher; hold the
                // LVGL lock so the two never try to transmit at the same time.
                if (lvgl_lock(100)) {
                    lcd_draw_bitmap_sync(0, 0, LCD_WIDTH, LCD_HEIGHT, fb->buf);
                    const void *back = ui_camera_back_bitmap();
                    if (back != NULL) {
                        lcd_draw_bitmap_sync(UI_CAM_BTN_X, UI_CAM_BTN_Y,
                                             UI_CAM_BTN_X + UI_CAM_BTN_W,
                                             UI_CAM_BTN_Y + UI_CAM_BTN_H, back);
                    }
                    if (camera_shutter_mode()) {
                        const void *shutter = ui_camera_shutter_bitmap();
                        if (shutter != NULL) {
                            lcd_draw_bitmap_sync(UI_CAM_SHUTTER_X, UI_CAM_SHUTTER_Y,
                                                 UI_CAM_SHUTTER_X + UI_CAM_SHUTTER_W,
                                                 UI_CAM_SHUTTER_Y + UI_CAM_SHUTTER_H,
                                                 shutter);
                        }
                    }
                    lvgl_unlock();
                }
            }
            esp_camera_fb_return(fb);
        }
        camera_unlock();

        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

/*
 * The camera task blocks for up to a few hundred milliseconds waiting for a
 * frame, so polling the touch there would miss short taps on the "Back"
 * overlay.  Poll it from a dedicated fast task instead.
 */
static void camera_touch_task(void *param)
{
    bool prev_shutter_mode = false;
    bool ignore_until_release = false;

    while (1) {
        if (!camera_mode_active()) {
            prev_shutter_mode = false;
            ignore_until_release = false;
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        bool shutter_mode = camera_shutter_mode();
        if (shutter_mode && !prev_shutter_mode) {
            // The "拍照识图" button overlaps the shutter area.  Ignore the
            // finger that opened the viewfinder until it is released.
            ignore_until_release = true;
        }
        prev_shutter_mode = shutter_mode;

        uint16_t x = 0;
        uint16_t y = 0;
        bool touched = lcd_touch_read(&x, &y);
        if (ignore_until_release) {
            if (!touched) {
                ignore_until_release = false;
            }
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        if (touched) {
            if (ui_camera_back_hit(x, y)) {
                ESP_LOGI(TAG, "camera back pressed");
                if (lvgl_lock(-1)) {
                    if (shutter_mode) {
                        ui_show_ai();
                    } else {
                        ui_show_menu();
                    }
                    lvgl_unlock();
                }
            } else if (shutter_mode && ui_camera_shutter_hit(x, y)) {
                bool ocr_mode = (app_mode == APP_MODE_OCR);
                ESP_LOGI(TAG, "%s shutter pressed", ocr_mode ? "OCR" : "vision");
                app_mode = APP_MODE_AI;
                vTaskDelay(pdMS_TO_TICKS(250));
                if (lvgl_lock(-1)) {
                    ui_show_ai();
                    lvgl_unlock();
                }
                bool started = ocr_mode ? voice_assistant_ocr() : voice_assistant_vision();
                if (!started) {
                    if (lvgl_lock(-1)) {
                        ui_ai_show_error(ocr_mode
                                             ? "摄像头忙或 OCR 任务未启动"
                                             : "摄像头忙或识图任务未启动");
                        lvgl_unlock();
                    }
                }
            }
        }

        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

/*
 * After an OTA update the new image boots in ESP_OTA_IMG_PENDING_VERIFY state.
 * Wait a few seconds to prove the image is stable, then cancel the rollback so
 * the next reboot keeps running it.  If the firmware crashes before that, the
 * bootloader falls back to the previous slot on the next reset.
 */
static void boot_confirm_task(void *param)
{
    vTaskDelay(pdMS_TO_TICKS(10000));
    ota_app_confirm_boot();
    vTaskDelete(NULL);
}

void app_main(void)
{
    ESP_LOGI(TAG, "app_main start, psram=%d KB, reset_reason=%d",
             (int)(esp_psram_get_size() / 1024), (int)esp_reset_reason());

    esp_err_t nvs_ret = nvs_flash_init();
    if (nvs_ret == ESP_ERR_NVS_NO_FREE_PAGES || nvs_ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_ret);

    bsp_camera_init();
    ESP_LOGI(TAG, "camera init done");

    lcd_init();
    ESP_LOGI(TAG, "lcd init done");

    wifi_app_init();
    ESP_LOGI(TAG, "wifi init done");

    ai_settings_init();
    time_app_init();
    timer_app_init();
    ota_app_init();
    ota_cloud_init();
    file_upload_init();

    xTaskCreatePinnedToCore(camera_task, "camera", 4096, NULL, 3, NULL, 1);

    if (lvgl_lock(-1)) {
        ui_init();
        lvgl_unlock();
    }

    ai_app_init();
    weather_app_init();
    audio_app_init();
    voice_assistant_init();
    xTaskCreatePinnedToCore(camera_touch_task, "cam_touch", 3072, NULL, 4, NULL, 0);
    xTaskCreate(boot_confirm_task, "ota_verify", 3072, NULL, 2, NULL);

    ESP_LOGI(TAG, "Ready");
}
