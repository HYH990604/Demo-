#ifndef __UI_H__
#define __UI_H__

#include <stdbool.h>
#include <stdint.h>

// "Back" button overlay drawn on top of the camera preview.
#define UI_CAM_BTN_X 6
#define UI_CAM_BTN_Y 6
#define UI_CAM_BTN_W 72
#define UI_CAM_BTN_H 32

#define UI_CAM_SHUTTER_X 110
#define UI_CAM_SHUTTER_Y 194
#define UI_CAM_SHUTTER_W 100
#define UI_CAM_SHUTTER_H 36

void ui_init(void);
void ui_show_menu(void);

// Weather screen
void ui_weather_show_loading(void);
void ui_weather_show_result(const char *text);
void ui_weather_show_error(const char *error);

// Audio test screen
void ui_audio_status(const char *text);

// OTA upgrade screen (shows version, device IP and upload progress)
void ui_ota_show(void);

// AI assistant screen
void ui_show_ai(void);
void ui_show_ai_settings(void);
void ui_show_vision_camera(void);
void ui_show_ocr_camera(void);
void ui_ai_clear_chat(void);
void ui_ai_show_question(const char *question);
void ui_ai_show_image(const uint16_t *pixels, uint16_t width, uint16_t height);
void ui_ai_stream_begin(void);
void ui_ai_stream_append(const char *text);
void ui_ai_stream_end(void);
void ui_ai_set_volume(int volume);
void ui_ai_set_status(const char *text, uint32_t color);
void ui_ai_show_answer(const char *answer);
void ui_ai_show_error(const char *error);

// Pre-rendered RGB565 bitmap of the camera "Back" button (NULL on failure).
const void *ui_camera_back_bitmap(void);
bool ui_camera_back_hit(uint16_t x, uint16_t y);

// Shutter overlay used only by the "拍照识图" camera preview.
const void *ui_camera_shutter_bitmap(void);
bool ui_camera_shutter_hit(uint16_t x, uint16_t y);

#endif
