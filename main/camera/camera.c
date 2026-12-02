#include <camera.h>
#include <esp_log.h>
#include <freertos/semphr.h>

static const char *TAG = "camera";

static SemaphoreHandle_t s_camera_mutex = NULL;

bool camera_lock(uint32_t timeout_ms)
{
    if (s_camera_mutex == NULL) {
        return false;
    }
    TickType_t ticks = (timeout_ms == UINT32_MAX) ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    return xSemaphoreTake(s_camera_mutex, ticks) == pdTRUE;
}

void camera_unlock(void)
{
    if (s_camera_mutex != NULL) {
        xSemaphoreGive(s_camera_mutex);
    }
}

void bsp_camera_init(void)
{
    s_camera_mutex = xSemaphoreCreateMutex();
    configASSERT(s_camera_mutex);

    camera_config_t cam_config = {
        .pin_pwdn = CAM_PIN_PWDN,
        .pin_reset = CAM_PIN_RESET,
        .pin_xclk = CAM_PIN_XCLK,
        .pin_sccb_scl = CAM_PIN_SIOC,
        .pin_sccb_sda = CAM_PIN_SIOD,
        .pin_d7 = CAM_PIN_D7,
        .pin_d6 = CAM_PIN_D6,
        .pin_d5 = CAM_PIN_D5,
        .pin_d4 = CAM_PIN_D4,
        .pin_d3 = CAM_PIN_D3,
        .pin_d2 = CAM_PIN_D2,
        .pin_d1 = CAM_PIN_D1,
        .pin_d0 = CAM_PIN_D0,
        .pin_vsync = CAM_PIN_VYSNC,
        .pin_href = CAM_PIN_HREF,
        .pin_pclk = CAM_PIN_PCLK,
        .ledc_timer = LEDC_TIMER_1,
        .ledc_channel = LEDC_CHANNEL_1,
        .xclk_freq_hz = 10000000,
        .pixel_format = PIXFORMAT_RGB565,
        .frame_size = FRAMESIZE_QVGA,
        .jpeg_quality = 0,
        .fb_count = 2,
        .fb_location = CAMERA_FB_IN_PSRAM,
        .grab_mode = CAMERA_GRAB_WHEN_EMPTY,
        .sccb_i2c_port = 1,
    };

    esp_err_t err = esp_camera_init(&cam_config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "camera init failed: 0x%x", err);
    }
}
