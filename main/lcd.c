#include "lcd.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_lcd_ili9341.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_touch.h"
#include "esp_lcd_touch_xpt2046.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "lcd";

volatile app_mode_t app_mode = APP_MODE_MENU;

esp_lcd_panel_handle_t panel_handle = NULL;
esp_lcd_touch_handle_t tp = NULL;
SemaphoreHandle_t lvgl_mux = NULL;

static lv_disp_drv_t disp_drv;
static lv_disp_t *disp = NULL;
static SemaphoreHandle_t direct_draw_done = NULL;

static volatile bool s_calibrating = false;
static volatile int s_cal_count = 0;
static uint16_t s_cal_raw_x[4];
static uint16_t s_cal_raw_y[4];

static int32_t s_cal_x_left = TOUCH_CAL_LEFT;
static int32_t s_cal_x_right = TOUCH_CAL_RIGHT;
static int32_t s_cal_y_top = TOUCH_CAL_TOP;
static int32_t s_cal_y_bottom = TOUCH_CAL_BOTTOM;

#define TOUCH_CAL_NAMESPACE "touch_cal"

static void touch_cal_apply(uint16_t *x, uint16_t *y)
{
    if (s_calibrating) {
        return;
    }

    int32_t dx = s_cal_x_right - s_cal_x_left;
    int32_t dy = s_cal_y_bottom - s_cal_y_top;
    if (dx <= 0 || dy <= 0) {
        return;
    }

    int32_t px = TOUCH_CAL_LEFT +
                 ((int32_t)*x - s_cal_x_left) *
                     (TOUCH_CAL_RIGHT - TOUCH_CAL_LEFT) / dx;
    int32_t py = TOUCH_CAL_TOP +
                 ((int32_t)*y - s_cal_y_top) *
                     (TOUCH_CAL_BOTTOM - TOUCH_CAL_TOP) / dy;

    if (px < 0) {
        px = 0;
    }
    if (px > LCD_WIDTH - 1) {
        px = LCD_WIDTH - 1;
    }
    if (py < 0) {
        py = 0;
    }
    if (py > LCD_HEIGHT - 1) {
        py = LCD_HEIGHT - 1;
    }

    *x = (uint16_t)px;
    *y = (uint16_t)py;
}

static void touch_cal_load(void)
{
    nvs_handle_t handle;
    if (nvs_open(TOUCH_CAL_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return;
    }

    int32_t xl = s_cal_x_left;
    int32_t xr = s_cal_x_right;
    int32_t yt = s_cal_y_top;
    int32_t yb = s_cal_y_bottom;

    esp_err_t e1 = nvs_get_i32(handle, "xl", &xl);
    esp_err_t e2 = nvs_get_i32(handle, "xr", &xr);
    esp_err_t e3 = nvs_get_i32(handle, "yt", &yt);
    esp_err_t e4 = nvs_get_i32(handle, "yb", &yb);
    nvs_close(handle);

    if (e1 == ESP_OK && e2 == ESP_OK && e3 == ESP_OK && e4 == ESP_OK) {
        s_cal_x_left = xl;
        s_cal_x_right = xr;
        s_cal_y_top = yt;
        s_cal_y_bottom = yb;
        ESP_LOGI(TAG, "Touch calibration loaded: XL=%ld XR=%ld YT=%ld YB=%ld\n",
                 (long)s_cal_x_left, (long)s_cal_x_right,
                 (long)s_cal_y_top, (long)s_cal_y_bottom);
    }
}

static void touch_cal_save(void)
{
    nvs_handle_t handle;
    if (nvs_open(TOUCH_CAL_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
        ESP_LOGW(TAG, "Could not open touch_cal NVS\n");
        return;
    }

    nvs_set_i32(handle, "xl", s_cal_x_left);
    nvs_set_i32(handle, "xr", s_cal_x_right);
    nvs_set_i32(handle, "yt", s_cal_y_top);
    nvs_set_i32(handle, "yb", s_cal_y_bottom);
    nvs_commit(handle);
    nvs_close(handle);

    ESP_LOGI(TAG, "Touch calibration saved: XL=%ld XR=%ld YT=%ld YB=%ld\n",
             (long)s_cal_x_left, (long)s_cal_x_right,
             (long)s_cal_y_top, (long)s_cal_y_bottom);
}

static bool example_notify_lvgl_flush_ready(esp_lcd_panel_io_handle_t panel_io,
                                            esp_lcd_panel_io_event_data_t *edata,
                                            void *user_ctx)
{
    BaseType_t need_yield = pdFALSE;
    xQueueGiveFromISR(direct_draw_done, &need_yield);
    lv_disp_flush_ready((lv_disp_drv_t *)user_ctx);
    return need_yield == pdTRUE;
}

static void example_lvgl_flush_cb(lv_disp_drv_t *drv, const lv_area_t *area,
                                  lv_color_t *color_map)
{
    esp_lcd_panel_handle_t panel = (esp_lcd_panel_handle_t)drv->user_data;
    esp_lcd_panel_draw_bitmap(panel, area->x1, area->y1,
                              area->x2 + 1, area->y2 + 1, color_map);
}

static void example_increase_lvgl_tick(void *arg)
{
    (void)arg;
    lv_tick_inc(EXAMPLE_LVGL_TICK_PERIOD_MS);
}

static void example_lvgl_touch_cb(lv_indev_drv_t *drv, lv_indev_data_t *data)
{
    uint16_t x = 0;
    uint16_t y = 0;
    uint16_t strength = 0;
    uint8_t count = 0;

    data->point.x = 0;
    data->point.y = 0;
    data->state = LV_INDEV_STATE_REL;

    if (app_mode == APP_MODE_CAMERA) {
        return;
    }

    esp_lcd_touch_handle_t touch = (esp_lcd_touch_handle_t)drv->user_data;
    if (touch == NULL) {
        return;
    }

    esp_lcd_touch_read_data(touch);
    if (esp_lcd_touch_get_coordinates(touch, &x, &y, &strength, &count, 1) &&
        count > 0) {
        touch_cal_apply(&x, &y);

        if (x > LCD_WIDTH - 1 || y > LCD_HEIGHT - 1 || strength == 0) {
            data->state = LV_INDEV_STATE_REL;
            return;
        }

        static uint32_t log_count = 0;
        if ((++log_count % 20) == 0) {
            ESP_LOGI(TAG, "Touch at (%d, %d) strength=%u\n", x, y, strength);
        }

        data->point.x = x;
        data->point.y = y;
        data->state = LV_INDEV_STATE_PR;
    }
}

static void example_lvgl_port_task(void *arg)
{
    (void)arg;
    uint32_t delay_ms = EXAMPLE_LVGL_TASK_MAX_DELAY_MS;

    while (1) {
        if (lvgl_lock(-1)) {
            delay_ms = lv_timer_handler();
            lvgl_unlock();
            if (delay_ms > EXAMPLE_LVGL_TASK_MAX_DELAY_MS) {
                delay_ms = EXAMPLE_LVGL_TASK_MAX_DELAY_MS;
            }
            if (delay_ms == 0) {
                delay_ms = 1;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
}

bool lvgl_lock(int timeout_ms)
{
    TickType_t ticks = (timeout_ms == -1) ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    return xQueueTakeMutexRecursive(lvgl_mux, ticks) == pdTRUE;
}

void lvgl_unlock(void)
{
    xQueueGiveMutexRecursive(lvgl_mux);
}

static void lcd_touch_bus_init(void)
{
    ESP_LOGI(TAG, "Initialize touch SPI bus (SCLK=%d MOSI=%d MISO=%d CS=%d)\n",
             EXAMPLE_PIN_NUM_TOUCH_SCLK, EXAMPLE_PIN_NUM_TOUCH_MOSI,
             EXAMPLE_PIN_NUM_TOUCH_MISO, EXAMPLE_PIN_NUM_TOUCH_CS);

    spi_bus_config_t buscfg = {
        .mosi_io_num = EXAMPLE_PIN_NUM_TOUCH_MOSI,
        .miso_io_num = EXAMPLE_PIN_NUM_TOUCH_MISO,
        .sclk_io_num = EXAMPLE_PIN_NUM_TOUCH_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 64,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(TOUCH_HOST, &buscfg, SPI_DMA_CH_AUTO));
}

static void lcd_touch_init(void)
{
    esp_lcd_panel_io_handle_t tp_io_handle = NULL;
    esp_lcd_panel_io_spi_config_t tp_io_config = {
        .cs_gpio_num = EXAMPLE_PIN_NUM_TOUCH_CS,
        .dc_gpio_num = -1,
        .spi_mode = 0,
        .pclk_hz = 1 * 1000 * 1000,
        .trans_queue_depth = 3,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)TOUCH_HOST,
                                             &tp_io_config, &tp_io_handle));

    esp_lcd_touch_config_t tp_cfg = {
        .x_max = LCD_HEIGHT,
        .y_max = LCD_WIDTH,
        .rst_gpio_num = -1,
        .int_gpio_num = -1,
        .flags = {
            .swap_xy = 1,
            .mirror_x = 0,
            .mirror_y = 0,
        },
    };
    ESP_ERROR_CHECK(esp_lcd_touch_new_spi_xpt2046(tp_io_handle, &tp_cfg, &tp));

    // Probe a few XPT2046 registers; the raw values make a floating MISO bus
    // (no controller / bad wiring) immediately obvious in the log.
    uint8_t data[2] = {0};

    esp_lcd_panel_io_rx_param(tp_io_handle, 0x87, data, 2);
    const char *state;
    if (data[0] == 0x00) {
        state = (data[1] == 0x00) ? "NOT ANSWERING" : "alive";
    } else if (data[0] == 0xFF) {
        state = (data[1] == 0xFF) ? "NOT ANSWERING" : "alive";
    } else {
        state = "alive";
    }
    ESP_LOGI(TAG, "XPT2046 TEMP0 raw = 0x%02X 0x%02X (%s)\n",
             data[0], data[1], state);

    esp_lcd_panel_io_rx_param(tp_io_handle, 0xA7, data, 2);
    ESP_LOGI(TAG, "XPT2046 BATTERY raw = 0x%02X 0x%02X\n", data[0], data[1]);

    esp_lcd_panel_io_rx_param(tp_io_handle, 0xB1, data, 2);
    ESP_LOGI(TAG, "XPT2046 Z1 raw = 0x%02X 0x%02X\n", data[0], data[1]);
}

esp_err_t lcd_draw_bitmap_sync(int x_start, int y_start, int x_end,
                               int y_end, const void *data)
{
    // Clear a stale completion token, then wait for this transfer.
    xSemaphoreTake(direct_draw_done, 0);

    esp_err_t err = esp_lcd_panel_draw_bitmap(panel_handle, x_start, y_start,
                                              x_end, y_end, data);
    if (err != ESP_OK) {
        return err;
    }

    if (xQueueSemaphoreTake(direct_draw_done, pdMS_TO_TICKS(100)) != pdTRUE) {
        static uint32_t timeouts = 0;
        timeouts++;
        if ((timeouts % 100) == 1) {
            ESP_LOGW(TAG, "direct draw timeout (%u)\n", (unsigned)timeouts);
        }
    }

    return err;
}

lv_disp_t *lcd_get_disp(void)
{
    return disp;
}

bool lcd_touch_read(uint16_t *x, uint16_t *y)
{
    uint8_t count = 0;

    if (tp == NULL) {
        return false;
    }

    esp_lcd_touch_read_data(tp);
    if (esp_lcd_touch_get_coordinates(tp, x, y, NULL, &count, 1)) {
        if (count > 0) {
            touch_cal_apply(x, y);
        }
        return count > 0;
    }

    return false;
}

void lcd_touch_calibration_start(void)
{
    s_calibrating = true;
    s_cal_count = 0;
    ESP_LOGI(TAG, "Touch calibration started\n");
}

int lcd_touch_calibration_add(uint16_t x, uint16_t y)
{
    if (!s_calibrating || s_cal_count < 0 || s_cal_count >= 4) {
        return 0;
    }

    s_cal_raw_x[s_cal_count] = x;
    s_cal_raw_y[s_cal_count] = y;
    s_cal_count++;

    ESP_LOGI(TAG, "cal point %d: raw (%u,%u)\n", s_cal_count, x, y);

    if (s_cal_count < 4) {
        return s_cal_count;
    }

    s_calibrating = false;

    int32_t xl = ((int32_t)s_cal_raw_x[0] + s_cal_raw_x[2]) / 2;
    int32_t xr = ((int32_t)s_cal_raw_x[1] + s_cal_raw_x[3]) / 2;
    int32_t yt = ((int32_t)s_cal_raw_y[0] + s_cal_raw_y[1]) / 2;
    int32_t yb = ((int32_t)s_cal_raw_y[2] + s_cal_raw_y[3]) / 2;

    if (xr - xl <= 149 || yb - yt <= 149) {
        ESP_LOGW(TAG, "Calibration rejected: XL=%ld XR=%ld YT=%ld YB=%ld\n",
                 (long)xl, (long)xr, (long)yt, (long)yb);
        return -1;
    }

    s_cal_x_left = xl;
    s_cal_x_right = xr;
    s_cal_y_top = yt;
    s_cal_y_bottom = yb;
    touch_cal_save();
    return 4;
}

void lcd_touch_calibration_cancel(void)
{
    s_calibrating = false;
    s_cal_count = 0;
}

void lcd_init(void)
{
    direct_draw_done = xSemaphoreCreateBinary();
    assert(direct_draw_done);

    touch_cal_load();

    ESP_LOGI(TAG, "Turn off LCD backlight\n");
    gpio_config_t bk_gpio_config = {
        .pin_bit_mask = 1ULL << EXAMPLE_PIN_NUM_BK_LIGHT,
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&bk_gpio_config));

    ESP_LOGI(TAG, "Initialize LCD SPI bus\n");
    spi_bus_config_t buscfg = {
        .mosi_io_num = EXAMPLE_PIN_NUM_MOSI,
        .miso_io_num = EXAMPLE_PIN_NUM_MISO,
        .sclk_io_num = EXAMPLE_PIN_NUM_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_WIDTH * EXAMPLE_LVGL_DRAW_BUF_LINES * sizeof(lv_color_t),
    };
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &buscfg, SPI_DMA_CH_AUTO));

    ESP_LOGI(TAG, "Install panel IO\n");
    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_io_spi_config_t io_config = {
        .cs_gpio_num = EXAMPLE_PIN_NUM_LCD_CS,
        .dc_gpio_num = EXAMPLE_PIN_NUM_LCD_DC,
        .spi_mode = 0,
        .pclk_hz = EXAMPLE_LCD_PIXEL_CLOCK_HZ,
        .trans_queue_depth = 10,
        .on_color_trans_done = example_notify_lvgl_flush_ready,
        .user_ctx = &disp_drv,
        .lcd_cmd_bits = EXAMPLE_LCD_CMD_BITS,
        .lcd_param_bits = EXAMPLE_LCD_PARAM_BITS,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST,
                                             &io_config, &io_handle));

    ESP_LOGI(TAG, "Install ILI9341 panel driver\n");
    esp_lcd_panel_dev_config_t panel_config = {
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR,
        .bits_per_pixel = 16,
        .reset_gpio_num = EXAMPLE_PIN_NUM_LCD_RST,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_ili9341(io_handle, &panel_config, &panel_handle));

    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(panel_handle, true));
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel_handle, true, true));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_handle, true));

    lcd_touch_bus_init();
    lcd_touch_init();

    ESP_LOGI(TAG, "Turn on LCD backlight\n");
    gpio_set_level(EXAMPLE_PIN_NUM_BK_LIGHT, EXAMPLE_LCD_BK_LIGHT_ON_LEVEL);

    ESP_LOGI(TAG, "Initialize LVGL library\n");
    lv_init();

    lv_color_t *buf1 = heap_caps_malloc(
        LCD_WIDTH * EXAMPLE_LVGL_DRAW_BUF_LINES * sizeof(lv_color_t), MALLOC_CAP_DMA);
    assert(buf1);
    lv_color_t *buf2 = heap_caps_malloc(
        LCD_WIDTH * EXAMPLE_LVGL_DRAW_BUF_LINES * sizeof(lv_color_t), MALLOC_CAP_DMA);
    assert(buf2);

    static lv_disp_draw_buf_t draw_buf;
    lv_disp_draw_buf_init(&draw_buf, buf1, buf2,
                          LCD_WIDTH * EXAMPLE_LVGL_DRAW_BUF_LINES);

    ESP_LOGI(TAG, "Register display driver to LVGL\n");
    lv_disp_drv_init(&disp_drv);
    disp_drv.hor_res = LCD_WIDTH;
    disp_drv.ver_res = LCD_HEIGHT;
    disp_drv.flush_cb = example_lvgl_flush_cb;
    disp_drv.draw_buf = &draw_buf;
    disp_drv.user_data = panel_handle;
    disp = lv_disp_drv_register(&disp_drv);

    lv_disp_set_theme(disp, lv_theme_default_init(
                                disp, lv_palette_main(LV_PALETTE_BLUE),
                                lv_palette_main(LV_PALETTE_RED), false,
                                LV_FONT_DEFAULT));

    ESP_LOGI(TAG, "Install LVGL tick timer\n");
    const esp_timer_create_args_t lvgl_tick_timer_args = {
        .callback = &example_increase_lvgl_tick,
        .name = "lvgl_tick",
    };
    esp_timer_handle_t lvgl_tick_timer = NULL;
    ESP_ERROR_CHECK(esp_timer_create(&lvgl_tick_timer_args, &lvgl_tick_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(
        lvgl_tick_timer, EXAMPLE_LVGL_TICK_PERIOD_MS * 1000));

    ESP_LOGI(TAG, "Register touch input device\n");
    static lv_indev_drv_t indev_drv;
    lv_indev_drv_init(&indev_drv);
    indev_drv.type = LV_INDEV_TYPE_POINTER;
    indev_drv.read_cb = example_lvgl_touch_cb;
    indev_drv.user_data = tp;
    lv_indev_drv_register(&indev_drv);

    lvgl_mux = xSemaphoreCreateRecursiveMutex();
    assert(lvgl_mux);

    ESP_LOGI(TAG, "Create LVGL task\n");
    xTaskCreatePinnedToCore(example_lvgl_port_task, "LVGL",
                            EXAMPLE_LVGL_TASK_STACK_SIZE, NULL,
                            EXAMPLE_LVGL_TASK_PRIORITY, NULL, 0);
}
