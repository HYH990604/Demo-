#ifndef __LCD_H__
#define __LCD_H__

#include "lvgl.h"
#include "esp_lcd_panel_ops.h"

// The LCD and the XPT2046 touch controller use two independent SPI buses.
// Per the ESP32-S3EXB schematic (TFT2.8 connector Y1), the touch lines are
// routed to dedicated GPIOs:
//   Y1 pin 3  CS   -> GPIO14   (LCD chip select)
//   Y1 pin 6  MOSI -> GPIO45   (LCD data)
//   Y1 pin 7  SCK  -> GPIO3    (LCD clock)
//   Y1 pin 9  MISO -> GPIO46   (LCD data)
//   Y1 pin 10 TCLK -> GPIO42   (touch clock)
//   Y1 pin 11 TCS  -> GPIO1    (touch chip select)
//   Y1 pin 12 TDIN -> GPIO2    (touch data in / MOSI)
//   Y1 pin 13 TDO  -> GPIO41   (touch data out / MISO)
//   Y1 pin 14 TIRQ -> not connected
// The touch controller therefore must NOT be attached to the LCD bus.
#define LCD_HOST   SPI2_HOST
#define TOUCH_HOST SPI3_HOST

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
//////////////////// Please update the following configuration according to your LCD spec //////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
#define EXAMPLE_LCD_PIXEL_CLOCK_HZ     (40 * 1000 * 1000)
#define EXAMPLE_LCD_BK_LIGHT_ON_LEVEL  1
#define EXAMPLE_LCD_BK_LIGHT_OFF_LEVEL !EXAMPLE_LCD_BK_LIGHT_ON_LEVEL
#define EXAMPLE_PIN_NUM_SCLK           3
#define EXAMPLE_PIN_NUM_MOSI           45
#define EXAMPLE_PIN_NUM_MISO           46
#define EXAMPLE_PIN_NUM_LCD_DC         47
#define EXAMPLE_PIN_NUM_LCD_RST        21
#define EXAMPLE_PIN_NUM_LCD_CS         14
#define EXAMPLE_PIN_NUM_BK_LIGHT       0

// Touch (XPT2046) dedicated pins, see the schematic notes above.
#define EXAMPLE_PIN_NUM_TOUCH_SCLK     42
#define EXAMPLE_PIN_NUM_TOUCH_CS       1
#define EXAMPLE_PIN_NUM_TOUCH_MOSI     2
#define EXAMPLE_PIN_NUM_TOUCH_MISO     41
#define EXAMPLE_PIN_NUM_TOUCH_IRQ      (-1)   // TIRQ is not routed

// Physical panel resolution (portrait, before swap_xy)
#define EXAMPLE_LCD_H_RES              240
#define EXAMPLE_LCD_V_RES              320

// Logical resolution used by LVGL and the camera (landscape, due to swap_xy)
#define LVGL_HOR_RES                   320
#define LVGL_VER_RES                   240

#define LCD_WIDTH  320
#define LCD_HEIGHT 240

// Bit number used to represent command and parameter
#define EXAMPLE_LCD_CMD_BITS           8
#define EXAMPLE_LCD_PARAM_BITS         8

#define EXAMPLE_LVGL_DRAW_BUF_LINES    16
#define EXAMPLE_LVGL_TICK_PERIOD_MS    2
#define EXAMPLE_LVGL_TASK_MAX_DELAY_MS 500
#define EXAMPLE_LVGL_TASK_MIN_DELAY_MS 1
#define EXAMPLE_LVGL_TASK_STACK_SIZE   (6 * 1024)
#define EXAMPLE_LVGL_TASK_PRIORITY     2

// Application screen / mode
typedef enum {
    APP_MODE_MENU = 0,
    APP_MODE_CAMERA,
    APP_MODE_WIFI,
    APP_MODE_AI,
    APP_MODE_VISION,
    APP_MODE_OCR,
    APP_MODE_WEATHER,
    APP_MODE_CALIB,
    APP_MODE_AUDIO,
} app_mode_t;

extern volatile app_mode_t app_mode;

void lcd_init(void);
lv_disp_t *lcd_get_disp(void);
bool lcd_touch_read(uint16_t *x, uint16_t *y);
esp_err_t lcd_draw_bitmap_sync(int x_start, int y_start, int x_end, int y_end, const void *data);

// Touch calibration targets (centers of the four + marks).
#define TOUCH_CAL_LEFT    16
#define TOUCH_CAL_RIGHT   304
#define TOUCH_CAL_TOP     16
#define TOUCH_CAL_BOTTOM  224

// Touch calibration (four-corner). Call start, then add() for each raw tap in
// the order top-left, top-right, bottom-left, bottom-right.
void lcd_touch_calibration_start(void);
int lcd_touch_calibration_add(uint16_t x, uint16_t y);
void lcd_touch_calibration_cancel(void);
bool lvgl_lock(int timeout_ms);
void lvgl_unlock(void);

#endif
