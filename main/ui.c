#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "lvgl.h"
#include "lcd.h"
#include "ui.h"
#include "wifi_app.h"
#include "ai_app.h"
#include "weather_app.h"
#include "audio_app.h"
#include "voice_assistant.h"
#include "ai_settings.h"
#include "ai_client.h"
#include "text_sanitize.h"
#include "ota_app.h"
#include "ota_cloud.h"
LV_FONT_DECLARE(lv_font_cjk_16);

/* ----------------------------- Screens ---------------------------------- */
static lv_obj_t *scr_menu = NULL;
static lv_obj_t *scr_wifi = NULL;
static lv_obj_t *scr_wifi_pw = NULL;
static lv_obj_t *scr_ai = NULL;
static lv_obj_t *scr_ai_cfg = NULL;
static lv_obj_t *scr_weather = NULL;
static lv_obj_t *scr_cal = NULL;
static lv_obj_t *scr_audio = NULL;
static lv_obj_t *scr_ota = NULL;
static lv_obj_t *ota_ver_label = NULL;
static lv_obj_t *ota_info_label = NULL;
static lv_obj_t *ota_bar = NULL;
static lv_obj_t *ota_status_label = NULL;
static lv_obj_t *audio_status_label = NULL;
static lv_obj_t *cal_instruction = NULL;
static lv_obj_t *cal_target = NULL;

static lv_obj_t *menu_list = NULL;
static lv_obj_t *menu_wifi_icon = NULL;
static lv_obj_t *menu_wifi_text = NULL;

static lv_obj_t *ai_status_label = NULL;
static lv_obj_t *ai_scroll = NULL;
static lv_obj_t *voice_btn_label = NULL;
static lv_obj_t *ai_stream_row = NULL;
static lv_obj_t *ai_stream_label = NULL;
static char *ai_stream_buf = NULL;
static size_t ai_stream_len = 0;
static uint32_t ai_stream_last_update = 0;

#define AI_STREAM_MAX 4096

#define AI_CHAT_MAX_ROWS 16

typedef struct {
    lv_img_dsc_t *dsc;
    uint8_t *data;
} chat_img_res_t;

static void chat_free_row_res(lv_obj_t *row)
{
    chat_img_res_t *res = lv_obj_get_user_data(row);
    if (res != NULL) {
        free(res->dsc);
        free(res->data);
        free(res);
        lv_obj_set_user_data(row, NULL);
    }
}

static void chat_trim_rows(void)
{
    if (ai_scroll == NULL) {
        return;
    }
    while (lv_obj_get_child_cnt(ai_scroll) >= AI_CHAT_MAX_ROWS) {
        lv_obj_t *oldest = lv_obj_get_child(ai_scroll, 0);
        if (oldest == NULL) {
            break;
        }
        chat_free_row_res(oldest);
        lv_obj_del(oldest);
    }
}
static lv_obj_t *ai_cfg_list = NULL;
static lv_obj_t *ai_cfg_web_sw = NULL;
static lv_obj_t *ai_cfg_ocr_sw = NULL;
static lv_obj_t *ai_cfg_file_sw = NULL;
static lv_obj_t *ai_vol_slider = NULL;
static lv_obj_t *ai_vol_label = NULL;
static lv_obj_t *ai_cfg_status = NULL;


static lv_obj_t *weather_status = NULL;
static lv_obj_t *weather_content = NULL;
static lv_obj_t *weather_scroll = NULL;

static lv_point_t s_menu_press_point;
static uint32_t s_menu_press_tick;
static int32_t s_menu_press_scroll_y;
static bool s_menu_press_valid;

static lv_event_cb_t s_pending_cb;
static int32_t s_pending_scroll_y;
static uint32_t s_pending_tick;
static bool s_pending_click;

/* ------------------------------ WiFi ------------------------------------- */
static lv_obj_t *wifi_list = NULL;
static lv_obj_t *wifi_pw_ssid_label = NULL;
static lv_obj_t *wifi_pw_ta = NULL;

static wifi_ap_record_t g_aps[WIFI_APP_MAX_SCAN_RESULTS];
static int g_ap_count = 0;
static char g_ssid[33] = "";
static char g_password[65] = "";

/* --------------------- Camera preview overlay ----------------------------- */
static uint8_t *cam_back_buf = NULL;
static uint8_t *cam_shutter_buf = NULL;

/* --------------------------- Callbacks ----------------------------------- */
static void back_to_menu_cb(lv_event_t *e)
{
    lcd_touch_calibration_cancel();
    voice_assistant_abort();
    audio_app_stop();
    app_mode = APP_MODE_MENU;
    lv_scr_load(scr_menu);
}

static void menu_camera_cb(lv_event_t *e)
{
    app_mode = APP_MODE_CAMERA;
}

static void menu_ai_cb(lv_event_t *e)
{
    ui_show_ai();
}

static void voice_btn_pressed_cb(lv_event_t *e)
{
    if (voice_assistant_begin()) {
        if (voice_btn_label != NULL) {
            lv_label_set_text(voice_btn_label, "松开结束");
        }
    } else if (voice_btn_label != NULL) {
        lv_label_set_text(voice_btn_label, "按住说话");
    }
}

static void voice_btn_released_cb(lv_event_t *e)
{
    if (voice_btn_label != NULL) {
        lv_label_set_text(voice_btn_label, "按住说话");
    }
    voice_assistant_end();
}

static void menu_weather_cb(lv_event_t *e)
{
    app_mode = APP_MODE_WEATHER;
    lv_scr_load(scr_weather);
    lv_obj_invalidate(scr_weather);
    weather_app_request();
}

static void weather_refresh_cb(lv_event_t *e)
{
    weather_app_request();
}

static void cal_set_target(int step)
{
    if (cal_target == NULL) {
        return;
    }
    const int16_t tx[4] = {TOUCH_CAL_LEFT, TOUCH_CAL_RIGHT, TOUCH_CAL_LEFT, TOUCH_CAL_RIGHT};
    const int16_t ty[4] = {TOUCH_CAL_TOP, TOUCH_CAL_TOP, TOUCH_CAL_BOTTOM, TOUCH_CAL_BOTTOM};
    if (step < 0 || step > 3) {
        step = 0;
    }
    lv_obj_clear_flag(cal_target, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_pos(cal_target, tx[step] - 15, ty[step] - 15);
}

static void menu_cal_cb(lv_event_t *e)
{
    app_mode = APP_MODE_CALIB;
    lv_scr_load(scr_cal);
    lv_obj_invalidate(scr_cal);
    lcd_touch_calibration_start();
    cal_set_target(0);
    if (cal_instruction != NULL) {
        lv_label_set_text(cal_instruction, "第1/4点：点击左上角的 +");
    }
}

static void menu_audio_cb(lv_event_t *e)
{
    app_mode = APP_MODE_AUDIO;
    lv_scr_load(scr_audio);
    lv_obj_invalidate(scr_audio);
    ui_audio_status("准备音频测试...");
    if (!audio_app_start_test()) {
        ui_audio_status("音频模块忙或初始化失败");
    }
}

static void menu_ota_cb(lv_event_t *e)
{
    ui_ota_show();
}

static void cal_screen_click_cb(lv_event_t *e)
{
    lv_indev_t *indev = lv_indev_get_act();
    if (indev == NULL) {
        return;
    }

    lv_point_t p;
    lv_indev_get_point(indev, &p);
    int count = lcd_touch_calibration_add((uint16_t)p.x, (uint16_t)p.y);

    if (count == 1) {
        cal_set_target(1);
        lv_label_set_text(cal_instruction, "第2/4点：点击右上角的 +");
    } else if (count == 2) {
        cal_set_target(2);
        lv_label_set_text(cal_instruction, "第3/4点：点击左下角的 +");
    } else if (count == 3) {
        cal_set_target(3);
        lv_label_set_text(cal_instruction, "第4/4点：点击右下角的 +");
    } else if (count == 4) {
        lv_obj_add_flag(cal_target, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(cal_instruction, "校准完成，点下方 Back 返回");
    } else if (count < 0) {
        lcd_touch_calibration_start();
        cal_set_target(0);
        lv_label_set_text(cal_instruction, "点击范围异常，请从左上角重新开始");
    }
}

static void wifi_trigger_scan(void);

static void menu_wifi_cb(lv_event_t *e)
{
    app_mode = APP_MODE_WIFI;
    lv_scr_load(scr_wifi);
    wifi_trigger_scan();
}

static void wifi_ap_click_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx < 0 || idx >= g_ap_count) return;

    strncpy(g_ssid, (char *)g_aps[idx].ssid, sizeof(g_ssid) - 1);
    g_ssid[sizeof(g_ssid) - 1] = '\0';

    char buf[96];
    snprintf(buf, sizeof(buf), "SSID: %s", g_ssid);
    lv_label_set_text(wifi_pw_ssid_label, buf);
    lv_textarea_set_text(wifi_pw_ta, "");
    lv_scr_load(scr_wifi_pw);
}

static void wifi_connect_task(void *arg)
{
    esp_err_t err = wifi_app_connect(g_ssid, g_password, 15000);

    if (lvgl_lock(-1)) {
        char buf[96];
        if (err == ESP_OK) {
            snprintf(buf, sizeof(buf), "Connected: %s", g_ssid);
        } else {
            snprintf(buf, sizeof(buf), "Failed: %s", g_ssid);
        }
        lv_label_set_text(wifi_pw_ssid_label, buf);
        lvgl_unlock();
    }
    vTaskDelete(NULL);
}

static void wifi_connect_btn_cb(lv_event_t *e)
{
    const char *pass = lv_textarea_get_text(wifi_pw_ta);
    strncpy(g_password, pass, sizeof(g_password) - 1);
    g_password[sizeof(g_password) - 1] = '\0';

    char buf[96];
    snprintf(buf, sizeof(buf), "Connecting: %s...", g_ssid);
    lv_label_set_text(wifi_pw_ssid_label, buf);

    xTaskCreate(wifi_connect_task, "wifi_conn", 4096, NULL, 5, NULL);
}

static void wifi_scan_task(void *arg)
{
    int n = wifi_app_scan(g_aps, WIFI_APP_MAX_SCAN_RESULTS);

    if (lvgl_lock(-1)) {
        lv_obj_clean(wifi_list);
        if (n <= 0) {
            lv_list_add_text(wifi_list, "No networks found");
        } else {
            g_ap_count = n;
            for (int i = 0; i < n; i++) {
                char label[64];
                snprintf(label, sizeof(label), "%s  (%d)", (char *)g_aps[i].ssid, g_aps[i].rssi);
                lv_obj_t *btn = lv_list_add_btn(wifi_list, LV_SYMBOL_WIFI, label);
                // The list text can contain non-ASCII (e.g. Chinese) SSIDs;
                // use the CJK font for the text label while keeping the
                // symbol icon in the default Montserrat font.
                lv_obj_t *txt = lv_obj_get_child(btn, -1);
                if (txt != NULL) {
                    lv_obj_set_style_text_font(txt, &lv_font_cjk_16, 0);
                }
                lv_obj_add_event_cb(btn, wifi_ap_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
            }
        }
        lvgl_unlock();
    }
    vTaskDelete(NULL);
}

static void wifi_trigger_scan(void)
{
    lv_obj_clean(wifi_list);
    lv_list_add_text(wifi_list, "Scanning...");
    xTaskCreate(wifi_scan_task, "wifi_scan", 4096, NULL, 5, NULL);
}

static void wifi_scan_btn_cb(lv_event_t *e)
{
    wifi_trigger_scan();
}

/* --------------------------- Screen builders ----------------------------- */
static void style_card(lv_obj_t *obj, lv_color_t accent)
{
    lv_obj_set_style_bg_color(obj, lv_color_hex(0x0E1628), 0);
    lv_obj_set_style_bg_grad_dir(obj, LV_GRAD_DIR_NONE, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(obj, accent, 0);
    lv_obj_set_style_border_width(obj, 1, 0);
    lv_obj_set_style_radius(obj, 10, 0);
    lv_obj_set_style_shadow_width(obj, 0, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_set_style_text_color(obj, lv_color_white(), 0);
}

static void menu_click_timer_cb(lv_timer_t *timer)
{
    if (!s_pending_click) {
        return;
    }
    if (lv_tick_elaps(s_pending_tick) < 150) {
        return;
    }

    // If the list moved in the meantime (including the first frames of a
    // momentum scroll), this was a swipe, not a tap.
    if (menu_list != NULL && lv_obj_get_scroll_y(menu_list) != s_pending_scroll_y) {
        s_pending_click = false;
        s_pending_cb = NULL;
        return;
    }

    lv_event_cb_t cb = s_pending_cb;
    s_pending_click = false;
    s_pending_cb = NULL;
    if (cb != NULL) {
        cb(NULL);
    }
}

static void menu_card_pressed_cb(lv_event_t *e)
{
    s_pending_click = false;
    s_pending_cb = NULL;

    lv_indev_t *indev = lv_indev_get_act();
    if (indev == NULL || menu_list == NULL) {
        s_menu_press_valid = false;
        return;
    }
    lv_indev_get_point(indev, &s_menu_press_point);
    s_menu_press_tick = lv_tick_get();
    s_menu_press_scroll_y = lv_obj_get_scroll_y(menu_list);
    s_menu_press_valid = true;
}

static void menu_card_press_lost_cb(lv_event_t *e)
{
    s_menu_press_valid = false;
}

static void menu_card_released_cb(lv_event_t *e)
{
    if (!s_menu_press_valid) {
        return;
    }
    s_menu_press_valid = false;

    lv_indev_t *indev = lv_indev_get_act();
    if (indev == NULL) {
        return;
    }

    lv_point_t p;
    lv_indev_get_point(indev, &p);
    int32_t dx = abs((int)p.x - (int)s_menu_press_point.x);
    int32_t dy = abs((int)p.y - (int)s_menu_press_point.y);
    int32_t scroll_delta = abs(lv_obj_get_scroll_y(menu_list) - s_menu_press_scroll_y);
    uint32_t elapsed = lv_tick_elaps(s_menu_press_tick);

    // A real tap moves very little, does not scroll the list, and is short.
    // Anything else is a swipe: do not trigger the card action.
    if (dx > 8 || dy > 8 || scroll_delta != 0 || elapsed < 40 || elapsed > 800) {
        return;
    }

    lv_event_cb_t cb = (lv_event_cb_t)(uintptr_t)lv_event_get_user_data(e);
    if (cb != NULL) {
        s_pending_cb = cb;
        s_pending_scroll_y = lv_obj_get_scroll_y(menu_list);
        s_pending_tick = lv_tick_get();
        s_pending_click = true;
    }
}

static lv_obj_t *create_menu_list_card(lv_obj_t *parent, const char *icon,
                                       const char *name, lv_color_t accent,
                                       lv_event_cb_t cb)
{
    lv_obj_t *btn = lv_btn_create(parent);
    lv_obj_set_size(btn, 304, 62);
    style_card(btn, accent);

    lv_obj_t *icon_bg = lv_obj_create(btn);
    lv_obj_set_size(icon_bg, 40, 40);
    lv_obj_align(icon_bg, LV_ALIGN_LEFT_MID, 10, 0);
    lv_obj_set_style_bg_color(icon_bg, accent, 0);
    lv_obj_set_style_bg_opa(icon_bg, LV_OPA_20, 0);
    lv_obj_set_style_border_color(icon_bg, accent, 0);
    lv_obj_set_style_border_width(icon_bg, 1, 0);
    lv_obj_set_style_radius(icon_bg, 20, 0);
    lv_obj_clear_flag(icon_bg, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *icon_lbl = lv_label_create(icon_bg);
    lv_label_set_text(icon_lbl, icon);
    lv_obj_set_style_text_color(icon_lbl, accent, 0);
    lv_obj_center(icon_lbl);

    lv_obj_t *name_lbl = lv_label_create(btn);
    lv_label_set_text(name_lbl, name);
    lv_obj_set_style_text_font(name_lbl, &lv_font_cjk_16, 0);
    lv_obj_align(name_lbl, LV_ALIGN_LEFT_MID, 62, 0);

    lv_obj_t *arrow = lv_label_create(btn);
    lv_label_set_text(arrow, LV_SYMBOL_RIGHT);
    lv_obj_set_style_text_color(arrow, lv_color_hex(0x4A5878), 0);
    lv_obj_align(arrow, LV_ALIGN_RIGHT_MID, -12, 0);

    lv_obj_add_event_cb(btn, menu_card_pressed_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(btn, menu_card_press_lost_cb, LV_EVENT_PRESS_LOST, NULL);
    lv_obj_add_event_cb(btn, menu_card_released_cb, LV_EVENT_RELEASED, (void *)(uintptr_t)cb);
    return btn;
}

static void menu_status_timer_cb(lv_timer_t *timer)
{
    wifi_app_status_t st;
    wifi_app_get_status(&st);

    if (st.connected) {
        lv_obj_set_style_text_color(menu_wifi_icon, lv_color_hex(0x00FF9C), 0);
        lv_label_set_text(menu_wifi_text, "ONLINE");
        lv_obj_set_style_text_color(menu_wifi_text, lv_color_hex(0x00FF9C), 0);
    } else {
        lv_obj_set_style_text_color(menu_wifi_icon, lv_color_hex(0x4A5878), 0);
        lv_label_set_text(menu_wifi_text, "OFFLINE");
        lv_obj_set_style_text_color(menu_wifi_text, lv_color_hex(0x4A5878), 0);
    }

}

static void create_menu_screen(void)
{
    scr_menu = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr_menu, lv_color_hex(0x060A14), 0);
    lv_obj_set_style_bg_grad_color(scr_menu, lv_color_hex(0x0B1830), 0);
    lv_obj_set_style_bg_grad_dir(scr_menu, LV_GRAD_DIR_VER, 0);
    lv_obj_clear_flag(scr_menu, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = lv_label_create(scr_menu);
    lv_label_set_text(title, "ESP32-S3  //  AI HUB");
    lv_obj_set_style_text_color(title, lv_color_hex(0x00E5FF), 0);
    lv_obj_set_pos(title, 10, 8);

    lv_obj_t *accent = lv_obj_create(scr_menu);
    lv_obj_set_size(accent, 300, 2);
    lv_obj_set_pos(accent, 10, 28);
    lv_obj_set_style_bg_color(accent, lv_color_hex(0x00A8FF), 0);
    lv_obj_set_style_bg_opa(accent, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(accent, 0, 0);
    lv_obj_set_style_radius(accent, 0, 0);
    lv_obj_clear_flag(accent, LV_OBJ_FLAG_SCROLLABLE);

    menu_wifi_icon = lv_label_create(scr_menu);
    lv_label_set_text(menu_wifi_icon, LV_SYMBOL_WIFI);
    lv_obj_set_style_text_color(menu_wifi_icon, lv_color_hex(0x4A5878), 0);
    lv_obj_align(menu_wifi_icon, LV_ALIGN_TOP_RIGHT, -78, 6);

    menu_wifi_text = lv_label_create(scr_menu);
    lv_label_set_text(menu_wifi_text, "OFFLINE");
    lv_obj_set_style_text_color(menu_wifi_text, lv_color_hex(0x4A5878), 0);
    lv_obj_align(menu_wifi_text, LV_ALIGN_TOP_RIGHT, -8, 6);

    menu_list = lv_obj_create(scr_menu);
    lv_obj_set_pos(menu_list, 0, 34);
    lv_obj_set_size(menu_list, 320, 206);
    lv_obj_set_style_bg_opa(menu_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(menu_list, 0, 0);
    lv_obj_set_style_pad_all(menu_list, 8, 0);
    lv_obj_set_style_pad_row(menu_list, 10, 0);
    lv_obj_set_flex_flow(menu_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(menu_list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_set_scroll_dir(menu_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(menu_list, LV_SCROLLBAR_MODE_AUTO);

    create_menu_list_card(menu_list, LV_SYMBOL_AUDIO, "AI 助手", lv_color_hex(0x00E5FF), menu_ai_cb);
    create_menu_list_card(menu_list, LV_SYMBOL_IMAGE, "摄像头", lv_color_hex(0x2E8BFF), menu_camera_cb);
    create_menu_list_card(menu_list, LV_SYMBOL_WIFI, "WiFi 设置", lv_color_hex(0x00FF9C), menu_wifi_cb);
    create_menu_list_card(menu_list, LV_SYMBOL_DOWNLOAD, "宁波天气", lv_color_hex(0xB26BFF), menu_weather_cb);
    create_menu_list_card(menu_list, LV_SYMBOL_SETTINGS, "触摸校准", lv_color_hex(0xFFC107), menu_cal_cb);
    create_menu_list_card(menu_list, LV_SYMBOL_PLAY, "音频测试", lv_color_hex(0x00FF9C), menu_audio_cb);
    create_menu_list_card(menu_list, LV_SYMBOL_UPLOAD, "系统升级", lv_color_hex(0xFF8A65), menu_ota_cb);
}

static void create_wifi_screen(void)
{
    scr_wifi = lv_obj_create(NULL);

    lv_obj_t *back = lv_btn_create(scr_wifi);
    lv_obj_set_size(back, 56, 30);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 4, 4);
    lv_obj_t *back_lbl = lv_label_create(back);
    lv_label_set_text(back_lbl, LV_SYMBOL_LEFT " Back");
    lv_obj_center(back_lbl);
    lv_obj_add_event_cb(back, back_to_menu_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *scan = lv_btn_create(scr_wifi);
    lv_obj_set_size(scan, 56, 30);
    lv_obj_align(scan, LV_ALIGN_TOP_RIGHT, -4, 4);
    lv_obj_t *scan_lbl = lv_label_create(scan);
    lv_label_set_text(scan_lbl, LV_SYMBOL_REFRESH);
    lv_obj_center(scan_lbl);
    lv_obj_add_event_cb(scan, wifi_scan_btn_cb, LV_EVENT_CLICKED, NULL);

    wifi_list = lv_list_create(scr_wifi);
    lv_obj_set_size(wifi_list, 312, 196);
    lv_obj_align(wifi_list, LV_ALIGN_BOTTOM_MID, 0, -4);
}

static void create_wifi_pw_screen(void)
{
    scr_wifi_pw = lv_obj_create(NULL);

    wifi_pw_ssid_label = lv_label_create(scr_wifi_pw);
    lv_label_set_text(wifi_pw_ssid_label, "SSID: ");
    lv_obj_set_style_text_font(wifi_pw_ssid_label, &lv_font_cjk_16, 0);
    lv_obj_align(wifi_pw_ssid_label, LV_ALIGN_TOP_MID, 0, 4);

    wifi_pw_ta = lv_textarea_create(scr_wifi_pw);
    lv_textarea_set_one_line(wifi_pw_ta, true);
    lv_textarea_set_password_mode(wifi_pw_ta, true);
    lv_textarea_set_placeholder_text(wifi_pw_ta, "Password");
    lv_obj_set_size(wifi_pw_ta, 240, 34);
    lv_obj_align(wifi_pw_ta, LV_ALIGN_TOP_MID, 0, 26);

    lv_obj_t *connect = lv_btn_create(scr_wifi_pw);
    lv_obj_set_size(connect, 110, 30);
    lv_obj_align(connect, LV_ALIGN_TOP_MID, -60, 66);
    lv_obj_t *connect_lbl = lv_label_create(connect);
    lv_label_set_text(connect_lbl, "Connect");
    lv_obj_center(connect_lbl);
    lv_obj_add_event_cb(connect, wifi_connect_btn_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *back = lv_btn_create(scr_wifi_pw);
    lv_obj_set_size(back, 110, 30);
    lv_obj_align(back, LV_ALIGN_TOP_MID, 60, 66);
    lv_obj_t *back_lbl = lv_label_create(back);
    lv_label_set_text(back_lbl, "Back");
    lv_obj_center(back_lbl);
    lv_obj_add_event_cb(back, back_to_menu_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *kb = lv_keyboard_create(scr_wifi_pw);
    lv_keyboard_set_textarea(kb, wifi_pw_ta);
    lv_obj_set_size(kb, 316, 132);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, -2);
}

/* ----------------------------- AI chat screen ---------------------------- */
static bool stream_begin_locked(void)
{
    if (ai_stream_label != NULL) {
        return true;
    }
    chat_trim_rows();

    ai_stream_buf = heap_caps_malloc(AI_STREAM_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ai_stream_buf == NULL) {
        return false;
    }
    ai_stream_buf[0] = '\0';
    ai_stream_len = 0;
    ai_stream_last_update = 0;

    lv_obj_t *row = lv_obj_create(ai_scroll);
    lv_obj_set_width(row, lv_pct(100));
    lv_obj_set_height(row, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    lv_obj_t *bubble = lv_obj_create(row);
    lv_obj_set_width(bubble, 260);
    lv_obj_set_height(bubble, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(bubble, lv_color_hex(0x16243A), 0);
    lv_obj_set_style_bg_opa(bubble, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(bubble, lv_color_hex(0x3A4A6A), 0);
    lv_obj_set_style_border_width(bubble, 1, 0);
    lv_obj_set_style_radius(bubble, 8, 0);
    lv_obj_set_style_pad_all(bubble, 8, 0);
    lv_obj_clear_flag(bubble, LV_OBJ_FLAG_SCROLLABLE);

    ai_stream_label = lv_label_create(bubble);
    lv_obj_set_width(ai_stream_label, 244);
    lv_label_set_long_mode(ai_stream_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(ai_stream_label, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(ai_stream_label, lv_color_white(), 0);
    lv_label_set_text(ai_stream_label, "");
    ai_stream_row = row;
    return true;
}

void ui_ai_stream_begin(void)
{
    if (!lvgl_lock(-1)) {
        return;
    }
    stream_begin_locked();
    lvgl_unlock();
}

void ui_ai_stream_append(const char *text)
{
    if (text == NULL || text[0] == '\0') {
        return;
    }
    if (!lvgl_lock(-1)) {
        return;
    }
    if (!stream_begin_locked()) {
        lvgl_unlock();
        return;
    }

    char clean[1024];
    text_sanitize(text, clean, sizeof(clean));
    text = clean;

    size_t len = strlen(text);
    size_t space = AI_STREAM_MAX - 1 - ai_stream_len;
    if (len > space) {
        len = space;
    }
    if (len > 0) {
        memcpy(ai_stream_buf + ai_stream_len, text, len);
        ai_stream_len += len;
        ai_stream_buf[ai_stream_len] = '\0';

        // Do not relayout/scroll for every SSE delta; that makes touch
        // scrolling stutter while an answer is being generated.
        bool punctuation = strpbrk(text, "。！？.!?\n") != NULL;
        if (punctuation || ai_stream_last_update == 0 ||
            lv_tick_elaps(ai_stream_last_update) >= 50) {
            lv_label_set_text(ai_stream_label, ai_stream_buf);
            lv_obj_update_layout(ai_scroll);
            lv_obj_scroll_to_y(ai_scroll, LV_COORD_MAX, LV_ANIM_OFF);
            ai_stream_last_update = lv_tick_get();
        }
    }
    lvgl_unlock();
}

void ui_ai_stream_end(void)
{
    if (!lvgl_lock(-1)) {
        return;
    }
    if (ai_stream_label != NULL && ai_stream_len == 0 && ai_stream_row != NULL) {
        lv_obj_del(ai_stream_row);
    } else if (ai_stream_label != NULL && ai_stream_buf != NULL) {
        lv_label_set_text(ai_stream_label, ai_stream_buf);
        lv_obj_update_layout(ai_scroll);
        lv_obj_scroll_to_y(ai_scroll, LV_COORD_MAX, LV_ANIM_OFF);
    }
    free(ai_stream_buf);
    ai_stream_buf = NULL;
    ai_stream_len = 0;
    ai_stream_label = NULL;
    ai_stream_row = NULL;
    if (ai_status_label != NULL) {
        lv_label_set_text(ai_status_label, "DONE");
        lv_obj_set_style_text_color(ai_status_label, lv_color_hex(0x00FF9C), 0);
    }
    lvgl_unlock();
}

static void chat_add(const char *text, bool user)
{
    if (ai_scroll == NULL || text == NULL || text[0] == '\0') {
        return;
    }

    size_t clean_cap = strlen(text) * 4 + 16;
    char *clean = heap_caps_malloc(clean_cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (clean != NULL) {
        text_sanitize(text, clean, clean_cap);
        text = clean;
    }

    chat_trim_rows();

    size_t len = strlen(text);
    int w = (int)len * 14 + 20;
    if (w < 80) w = 80;
    if (w > 260) w = 260;

    lv_obj_t *row = lv_obj_create(ai_scroll);
    lv_obj_set_width(row, lv_pct(100));
    lv_obj_set_height(row, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row,
                          user ? LV_FLEX_ALIGN_END : LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    lv_obj_t *bubble = lv_obj_create(row);
    lv_obj_set_width(bubble, w);
    lv_obj_set_height(bubble, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(bubble, lv_color_hex(user ? 0x1E5AA8 : 0x16243A), 0);
    lv_obj_set_style_bg_opa(bubble, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(bubble, lv_color_hex(user ? 0x2E8BFF : 0x3A4A6A), 0);
    lv_obj_set_style_border_width(bubble, 1, 0);
    lv_obj_set_style_radius(bubble, 8, 0);
    lv_obj_set_style_pad_all(bubble, 8, 0);
    lv_obj_clear_flag(bubble, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *label = lv_label_create(bubble);
    lv_obj_set_width(label, w - 16);
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(label, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(label, lv_color_white(), 0);
    lv_label_set_text(label, text);

    lv_obj_update_layout(ai_scroll);
    lv_obj_scroll_to_y(ai_scroll, LV_COORD_MAX, LV_ANIM_OFF);
    free(clean);
}

void ui_ai_show_image(const uint16_t *pixels, uint16_t width, uint16_t height)
{
    if (!lvgl_lock(-1)) {
        return;
    }
    if (ai_scroll == NULL || pixels == NULL || width == 0 || height == 0) {
        lvgl_unlock();
        return;
    }

    chat_trim_rows();

    lv_img_dsc_t *dsc = heap_caps_malloc(sizeof(lv_img_dsc_t),
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *data = heap_caps_malloc((size_t)width * height * 2,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    chat_img_res_t *res = heap_caps_malloc(sizeof(chat_img_res_t),
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (dsc == NULL || data == NULL || res == NULL) {
        free(dsc);
        free(data);
        free(res);
        lvgl_unlock();
        return;
    }
    memcpy(data, pixels, (size_t)width * height * 2);

    dsc->header.always_zero = 0;
    dsc->header.w = width;
    dsc->header.h = height;
    dsc->header.cf = LV_IMG_CF_TRUE_COLOR;
    dsc->data_size = (uint32_t)width * height * 2;
    dsc->data = data;

    lv_obj_t *row = lv_obj_create(ai_scroll);
    lv_obj_set_width(row, lv_pct(100));
    lv_obj_set_height(row, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_END,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    lv_obj_t *bubble = lv_obj_create(row);
    lv_obj_set_size(bubble, width + 8, height + 8);
    lv_obj_set_style_bg_color(bubble, lv_color_hex(0x16243A), 0);
    lv_obj_set_style_bg_opa(bubble, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(bubble, lv_color_hex(0x2E8BFF), 0);
    lv_obj_set_style_border_width(bubble, 1, 0);
    lv_obj_set_style_radius(bubble, 8, 0);
    lv_obj_set_style_pad_all(bubble, 4, 0);
    lv_obj_clear_flag(bubble, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *img = lv_img_create(bubble);
    lv_img_set_src(img, dsc);
    lv_obj_center(img);

    res->dsc = dsc;
    res->data = data;
    lv_obj_set_user_data(row, res);

    lv_obj_update_layout(ai_scroll);
    lv_obj_scroll_to_y(ai_scroll, LV_COORD_MAX, LV_ANIM_OFF);
    lvgl_unlock();
}

void ui_ai_set_volume(int volume)
{
    if (!lvgl_lock(-1)) {
        return;
    }
    if (volume < 0) volume = 0;
    if (volume > 100) volume = 100;

    if (ai_vol_slider != NULL) {
        lv_slider_set_value(ai_vol_slider, volume, LV_ANIM_OFF);
    }
    if (ai_vol_label != NULL) {
        char buf[24];
        snprintf(buf, sizeof(buf), "%d%%", volume);
        lv_label_set_text(ai_vol_label, buf);
    }
    lvgl_unlock();
}

void ui_ai_set_status(const char *text, uint32_t color)
{
    if (!lvgl_lock(-1)) {
        return;
    }
    if (ai_status_label == NULL) {
        lvgl_unlock();
        return;
    }
    lv_label_set_text(ai_status_label, text ? text : "");
    lv_obj_set_style_text_color(ai_status_label, lv_color_hex(color), 0);
    lvgl_unlock();
}

static void update_file_hint(void)
{
    if (ai_cfg_status == NULL || !ai_settings_get()->file_input) {
        return;
    }

    wifi_app_status_t st;
    wifi_app_get_status(&st);
    if (st.connected) {
        char buf[48];
        snprintf(buf, sizeof(buf), "上传: http://%s/", st.ip);
        lv_label_set_text(ai_cfg_status, buf);
        lv_obj_set_style_text_color(ai_cfg_status, lv_color_hex(0x8FC2FF), 0);
    } else {
        lv_label_set_text(ai_cfg_status, "文件输入需先连接 WiFi");
        lv_obj_set_style_text_color(ai_cfg_status, lv_color_hex(0xFFC107), 0);
    }
}

static void ai_cfg_switch_cb(lv_event_t *e)
{
    lv_obj_t *sw = lv_event_get_target(e);
    bool checked = lv_obj_has_state(sw, LV_STATE_CHECKED);

    if (sw == ai_cfg_web_sw) {
        ai_settings_set_web_search(checked);
    } else if (sw == ai_cfg_ocr_sw) {
        ai_settings_set_ocr(checked);
    } else if (sw == ai_cfg_file_sw) {
        ai_settings_set_file_input(checked);
    }

    if (ai_cfg_status != NULL) {
        if (sw == ai_cfg_file_sw) {
            if (checked) {
                update_file_hint();
            } else {
                lv_label_set_text(ai_cfg_status, "文件输入已关闭");
                lv_obj_set_style_text_color(ai_cfg_status, lv_color_hex(0x8A9AB8), 0);
            }
        } else {
            lv_label_set_text(ai_cfg_status, "已保存");
            lv_obj_set_style_text_color(ai_cfg_status, lv_color_hex(0x00FF9C), 0);
        }
    }
}

static lv_obj_t *create_ai_cfg_row(lv_obj_t *parent, const char *title,
                                  const char *subtitle, bool checked)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_set_size(row, 304, 58);
    style_card(row, lv_color_hex(0x1E5FA8));
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *name = lv_label_create(row);
    lv_label_set_text(name, title);
    lv_obj_set_style_text_font(name, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(name, lv_color_white(), 0);
    lv_obj_set_pos(name, 12, 6);

    lv_obj_t *desc = lv_label_create(row);
    lv_label_set_text(desc, subtitle);
    lv_obj_set_width(desc, 214);
    lv_label_set_long_mode(desc, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(desc, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(desc, lv_color_hex(0x8A9AB8), 0);
    lv_obj_set_pos(desc, 12, 27);

    lv_obj_t *sw = lv_switch_create(row);
    lv_obj_set_size(sw, 44, 22);
    lv_obj_align(sw, LV_ALIGN_RIGHT_MID, -10, 0);
    if (checked) {
        lv_obj_add_state(sw, LV_STATE_CHECKED);
    }
    lv_obj_add_event_cb(sw, ai_cfg_switch_cb, LV_EVENT_VALUE_CHANGED, NULL);

    return sw;
}

static void volume_changed_cb(lv_event_t *e)
{
    int volume = lv_slider_get_value(ai_vol_slider);
    audio_app_set_volume(volume);
    if (ai_vol_label != NULL) {
        char buf[24];
        snprintf(buf, sizeof(buf), "%d%%", volume);
        lv_label_set_text(ai_vol_label, buf);
    }
    if (ai_cfg_status != NULL) {
        lv_label_set_text(ai_cfg_status, "音量已调整");
        lv_obj_set_style_text_color(ai_cfg_status, lv_color_hex(0x8FC2FF), 0);
    }
}

static void volume_released_cb(lv_event_t *e)
{
    audio_app_save_volume();
    if (ai_cfg_status != NULL) {
        lv_label_set_text(ai_cfg_status, "音量已保存");
        lv_obj_set_style_text_color(ai_cfg_status, lv_color_hex(0x00FF9C), 0);
    }
}

static void create_volume_row(lv_obj_t *parent)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_set_size(row, 304, 70);
    style_card(row, lv_color_hex(0xB26BFF));
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *name = lv_label_create(row);
    lv_label_set_text(name, "播放音量");
    lv_obj_set_style_text_font(name, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(name, lv_color_white(), 0);
    lv_obj_set_pos(name, 12, 6);

    ai_vol_label = lv_label_create(row);
    lv_obj_set_style_text_font(ai_vol_label, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(ai_vol_label, lv_color_hex(0x8FC2FF), 0);
    lv_obj_align(ai_vol_label, LV_ALIGN_TOP_RIGHT, -12, 7);

    ai_vol_slider = lv_slider_create(row);
    lv_obj_set_size(ai_vol_slider, 276, 12);
    lv_obj_set_pos(ai_vol_slider, 12, 38);
    lv_slider_set_range(ai_vol_slider, 0, 100);
    lv_slider_set_value(ai_vol_slider, audio_app_get_volume(), LV_ANIM_OFF);
    lv_obj_add_event_cb(ai_vol_slider, volume_changed_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(ai_vol_slider, volume_released_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(ai_vol_slider, volume_released_cb, LV_EVENT_PRESS_LOST, NULL);

    char buf[24];
    snprintf(buf, sizeof(buf), "%d%%", audio_app_get_volume());
    lv_label_set_text(ai_vol_label, buf);
}

static void clear_chat_cb(lv_event_t *e)
{
    ui_ai_clear_chat();
    if (ai_cfg_status != NULL) {
        lv_label_set_text(ai_cfg_status, "对话记录已清空");
        lv_obj_set_style_text_color(ai_cfg_status, lv_color_hex(0x00FF9C), 0);
    }
}

static void create_clear_chat_row(lv_obj_t *parent)
{
    lv_obj_t *btn = lv_btn_create(parent);
    lv_obj_set_size(btn, 304, 40);
    lv_obj_set_style_bg_color(btn, lv_color_hex(0x2A1830), 0);
    lv_obj_set_style_border_color(btn, lv_color_hex(0xFF5252), 0);
    lv_obj_set_style_border_width(btn, 1, 0);
    lv_obj_set_style_radius(btn, 10, 0);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, "清空对话记录");
    lv_obj_set_style_text_font(lbl, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(0xFF8A8A), 0);
    lv_obj_center(lbl);
    lv_obj_add_event_cb(btn, clear_chat_cb, LV_EVENT_CLICKED, NULL);
}

static void back_to_ai_cb(lv_event_t *e)
{
    voice_assistant_abort();
    audio_app_stop();
    ui_show_ai();
}

static void ai_cfg_btn_cb(lv_event_t *e)
{
    ui_show_ai_settings();
}

static void create_ai_settings_screen(void)
{
    scr_ai_cfg = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr_ai_cfg, lv_color_hex(0x060A14), 0);
    lv_obj_set_style_bg_grad_color(scr_ai_cfg, lv_color_hex(0x0B1830), 0);
    lv_obj_set_style_bg_grad_dir(scr_ai_cfg, LV_GRAD_DIR_VER, 0);
    lv_obj_clear_flag(scr_ai_cfg, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *back = lv_btn_create(scr_ai_cfg);
    lv_obj_set_size(back, 58, 30);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 4, 4);
    lv_obj_t *back_lbl = lv_label_create(back);
    lv_label_set_text(back_lbl, LV_SYMBOL_LEFT " Back");
    lv_obj_center(back_lbl);
    lv_obj_add_event_cb(back, back_to_ai_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *title = lv_label_create(scr_ai_cfg);
    lv_label_set_text(title, "AI 设置");
    lv_obj_set_style_text_font(title, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0x00E5FF), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 9);

    ai_cfg_list = lv_obj_create(scr_ai_cfg);
    lv_obj_set_pos(ai_cfg_list, 0, 38);
    lv_obj_set_size(ai_cfg_list, 320, 198);
    lv_obj_set_style_bg_opa(ai_cfg_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ai_cfg_list, 0, 0);
    lv_obj_set_style_pad_all(ai_cfg_list, 8, 0);
    lv_obj_set_style_pad_row(ai_cfg_list, 8, 0);
    lv_obj_set_flex_flow(ai_cfg_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(ai_cfg_list, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_set_scroll_dir(ai_cfg_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(ai_cfg_list, LV_SCROLLBAR_MODE_AUTO);

    const ai_settings_t *cfg = ai_settings_get();
    ai_cfg_web_sw = create_ai_cfg_row(ai_cfg_list, "联网搜索",
                                      "默认开启，模型自动判断是否搜索",
                                      cfg->web_search);
    ai_cfg_ocr_sw = create_ai_cfg_row(ai_cfg_list, "拍照 OCR",
                                      "拍照识别文字，再交给 AI 整理",
                                      cfg->ocr);
    ai_cfg_file_sw = create_ai_cfg_row(ai_cfg_list, "文件输入",
                                       "手机上传 PDF/图片（需 WiFi）",
                                       cfg->file_input);
    create_volume_row(ai_cfg_list);
    create_clear_chat_row(ai_cfg_list);

    ai_cfg_status = lv_label_create(ai_cfg_list);
    lv_obj_set_width(ai_cfg_status, 304);
    lv_obj_set_style_pad_top(ai_cfg_status, 2, 0);
    lv_label_set_text(ai_cfg_status, "");
    lv_obj_set_style_text_font(ai_cfg_status, &lv_font_cjk_16, 0);
    update_file_hint();
}

void ui_show_ai_settings(void)
{
    if (!lvgl_lock(-1)) {
        return;
    }
    app_mode = APP_MODE_AI;
    lv_scr_load(scr_ai_cfg);
    update_file_hint();
    ui_ai_set_volume(audio_app_get_volume());
    if (ai_cfg_list != NULL) {
        lv_obj_scroll_to_y(ai_cfg_list, 0, LV_ANIM_OFF);
    }
    lv_obj_invalidate(scr_ai_cfg);
    lvgl_unlock();
}

static void ocr_btn_cb(lv_event_t *e)
{
    if (!ai_settings_get()->ocr) {
        ui_ai_show_error("请先在 AI 设置中开启 OCR");
        return;
    }
    ui_show_ocr_camera();
}

static void vision_btn_cb(lv_event_t *e)
{
    ui_show_vision_camera();
}

static void create_ai_screen(void)
{
    scr_ai = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr_ai, lv_color_hex(0x060A14), 0);
    lv_obj_set_style_bg_grad_color(scr_ai, lv_color_hex(0x0B1830), 0);
    lv_obj_set_style_bg_grad_dir(scr_ai, LV_GRAD_DIR_VER, 0);
    lv_obj_clear_flag(scr_ai, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *back = lv_btn_create(scr_ai);
    lv_obj_set_size(back, 58, 30);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 4, 4);
    lv_obj_t *back_lbl = lv_label_create(back);
    lv_label_set_text(back_lbl, LV_SYMBOL_LEFT " Back");
    lv_obj_center(back_lbl);
    lv_obj_add_event_cb(back, back_to_menu_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *title = lv_label_create(scr_ai);
    lv_label_set_text(title, "DEEPSEEK");
    lv_obj_set_style_text_color(title, lv_color_hex(0x00E5FF), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 9);

    lv_obj_t *cfg_btn = lv_btn_create(scr_ai);
    lv_obj_set_size(cfg_btn, 28, 26);
    lv_obj_align(cfg_btn, LV_ALIGN_TOP_LEFT, 66, 6);
    lv_obj_set_style_bg_color(cfg_btn, lv_color_hex(0x16243A), 0);
    lv_obj_set_style_border_color(cfg_btn, lv_color_hex(0x3A4A6A), 0);
    lv_obj_set_style_border_width(cfg_btn, 1, 0);
    lv_obj_set_style_radius(cfg_btn, 6, 0);
    lv_obj_t *cfg_lbl = lv_label_create(cfg_btn);
    lv_label_set_text(cfg_lbl, LV_SYMBOL_SETTINGS);
    lv_obj_set_style_text_color(cfg_lbl, lv_color_hex(0x8FC2FF), 0);
    lv_obj_center(cfg_lbl);
    lv_obj_add_event_cb(cfg_btn, ai_cfg_btn_cb, LV_EVENT_CLICKED, NULL);

    ai_status_label = lv_label_create(scr_ai);
    lv_label_set_text(ai_status_label, "READY");
    lv_obj_set_style_text_font(ai_status_label, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(ai_status_label, lv_color_hex(0x00FF9C), 0);
    lv_obj_align(ai_status_label, LV_ALIGN_TOP_RIGHT, -6, 10);

    ai_scroll = lv_obj_create(scr_ai);
    lv_obj_set_pos(ai_scroll, 8, 40);
    lv_obj_set_size(ai_scroll, 304, 162);
    lv_obj_set_style_bg_color(ai_scroll, lv_color_hex(0x0A1220), 0);
    lv_obj_set_style_border_color(ai_scroll, lv_color_hex(0x1E5FA8), 0);
    lv_obj_set_style_border_width(ai_scroll, 1, 0);
    lv_obj_set_style_radius(ai_scroll, 8, 0);
    lv_obj_set_style_pad_all(ai_scroll, 8, 0);
    lv_obj_set_scroll_dir(ai_scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(ai_scroll, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_flex_flow(ai_scroll, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(ai_scroll, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(ai_scroll, 6, 0);

    chat_add("你好，我是 DeepSeek 助手。按住下方按钮说话。", false);

    lv_obj_t *voice_btn = lv_btn_create(scr_ai);
    lv_obj_set_size(voice_btn, 118, 30);
    lv_obj_align(voice_btn, LV_ALIGN_BOTTOM_LEFT, 6, -4);
    lv_obj_set_style_bg_color(voice_btn, lv_color_hex(0x0B5D3B), 0);
    lv_obj_set_style_border_color(voice_btn, lv_color_hex(0x00FF9C), 0);
    lv_obj_set_style_border_width(voice_btn, 1, 0);
    lv_obj_set_style_radius(voice_btn, 8, 0);

    voice_btn_label = lv_label_create(voice_btn);
    lv_label_set_text(voice_btn_label, "按住说话");
    lv_obj_set_style_text_font(voice_btn_label, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(voice_btn_label, lv_color_white(), 0);
    lv_obj_center(voice_btn_label);

    lv_obj_add_event_cb(voice_btn, voice_btn_pressed_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(voice_btn, voice_btn_released_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(voice_btn, voice_btn_released_cb, LV_EVENT_PRESS_LOST, NULL);

    lv_obj_t *vision_btn = lv_btn_create(scr_ai);
    lv_obj_set_size(vision_btn, 88, 30);
    lv_obj_align(vision_btn, LV_ALIGN_BOTTOM_LEFT, 128, -4);
    lv_obj_set_style_bg_color(vision_btn, lv_color_hex(0x24325A), 0);
    lv_obj_set_style_border_color(vision_btn, lv_color_hex(0x00E5FF), 0);
    lv_obj_set_style_border_width(vision_btn, 1, 0);
    lv_obj_set_style_radius(vision_btn, 8, 0);

    lv_obj_t *vision_lbl = lv_label_create(vision_btn);
    lv_label_set_text(vision_lbl, "拍照识图");
    lv_obj_set_style_text_font(vision_lbl, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(vision_lbl, lv_color_white(), 0);
    lv_obj_center(vision_lbl);
    lv_obj_add_event_cb(vision_btn, vision_btn_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *ocr_btn = lv_btn_create(scr_ai);
    lv_obj_set_size(ocr_btn, 84, 30);
    lv_obj_align(ocr_btn, LV_ALIGN_BOTTOM_LEFT, 220, -4);
    lv_obj_set_style_bg_color(ocr_btn, lv_color_hex(0x24325A), 0);
    lv_obj_set_style_border_color(ocr_btn, lv_color_hex(0xB26BFF), 0);
    lv_obj_set_style_border_width(ocr_btn, 1, 0);
    lv_obj_set_style_radius(ocr_btn, 8, 0);

    lv_obj_t *ocr_lbl = lv_label_create(ocr_btn);
    lv_label_set_text(ocr_lbl, "OCR");
    lv_obj_set_style_text_font(ocr_lbl, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(ocr_lbl, lv_color_white(), 0);
    lv_obj_center(ocr_lbl);
    lv_obj_add_event_cb(ocr_btn, ocr_btn_cb, LV_EVENT_CLICKED, NULL);
}

void ui_show_ai(void)
{
    if (!lvgl_lock(-1)) {
        return;
    }
    app_mode = APP_MODE_AI;
    lv_scr_load(scr_ai);
    lv_obj_invalidate(scr_ai);
    lvgl_unlock();
}

void ui_ai_clear_chat(void)
{
    if (!lvgl_lock(-1)) {
        return;
    }
    free(ai_stream_buf);
    ai_stream_buf = NULL;
    ai_stream_len = 0;
    ai_stream_label = NULL;
    ai_stream_row = NULL;

    if (ai_scroll != NULL) {
        while (lv_obj_get_child_cnt(ai_scroll) > 0) {
            lv_obj_t *child = lv_obj_get_child(ai_scroll, 0);
            chat_free_row_res(child);
            lv_obj_del(child);
        }
    }
    ai_client_clear_history();
    lvgl_unlock();
}

void ui_show_vision_camera(void)
{
    if (!lvgl_lock(-1)) {
        return;
    }
    app_mode = APP_MODE_VISION;
    lv_scr_load(scr_ai);
    lv_obj_invalidate(scr_ai);
    lvgl_unlock();
}

void ui_show_ocr_camera(void)
{
    if (!lvgl_lock(-1)) {
        return;
    }
    app_mode = APP_MODE_OCR;
    lv_scr_load(scr_ai);
    lv_obj_invalidate(scr_ai);
    lvgl_unlock();
}

void ui_ai_show_question(const char *question)
{
    if (!lvgl_lock(-1)) {
        return;
    }
    chat_add(question, true);
    ui_ai_set_status("THINKING...", 0xFFC107);
    lvgl_unlock();
}

void ui_ai_show_answer(const char *answer)
{
    if (!lvgl_lock(-1)) {
        return;
    }
    chat_add(answer, false);
    ui_ai_set_status("DONE", 0x00FF9C);
    lvgl_unlock();
}

void ui_ai_show_error(const char *error)
{
    if (!lvgl_lock(-1)) {
        return;
    }
    chat_add(error, false);
    ui_ai_set_status("ERROR", 0xFF5252);
    lvgl_unlock();
}

/* --------------------------- Weather screen ------------------------------ */
static void create_weather_screen(void)
{
    scr_weather = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr_weather, lv_color_hex(0x060A14), 0);
    lv_obj_set_style_bg_grad_color(scr_weather, lv_color_hex(0x0B1830), 0);
    lv_obj_set_style_bg_grad_dir(scr_weather, LV_GRAD_DIR_VER, 0);
    lv_obj_clear_flag(scr_weather, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *back = lv_btn_create(scr_weather);
    lv_obj_set_size(back, 58, 30);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 4, 4);
    lv_obj_t *back_lbl = lv_label_create(back);
    lv_label_set_text(back_lbl, LV_SYMBOL_LEFT " Back");
    lv_obj_center(back_lbl);
    lv_obj_add_event_cb(back, back_to_menu_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *title = lv_label_create(scr_weather);
    lv_label_set_text(title, "宁波天气");
    lv_obj_set_style_text_font(title, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0xB26BFF), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 9);

    lv_obj_t *refresh = lv_btn_create(scr_weather);
    lv_obj_set_size(refresh, 40, 30);
    lv_obj_align(refresh, LV_ALIGN_TOP_RIGHT, -4, 4);
    lv_obj_t *refresh_lbl = lv_label_create(refresh);
    lv_label_set_text(refresh_lbl, LV_SYMBOL_REFRESH);
    lv_obj_center(refresh_lbl);
    lv_obj_add_event_cb(refresh, weather_refresh_cb, LV_EVENT_CLICKED, NULL);

    weather_status = lv_label_create(scr_weather);
    lv_label_set_text(weather_status, "READY");
    lv_obj_set_style_text_color(weather_status, lv_color_hex(0x8A9AB8), 0);
    lv_obj_align(weather_status, LV_ALIGN_TOP_MID, 0, 34);

    weather_scroll = lv_obj_create(scr_weather);
    lv_obj_set_pos(weather_scroll, 8, 54);
    lv_obj_set_size(weather_scroll, 304, 178);
    lv_obj_set_style_bg_color(weather_scroll, lv_color_hex(0x0A1220), 0);
    lv_obj_set_style_border_color(weather_scroll, lv_color_hex(0x7A4BFF), 0);
    lv_obj_set_style_border_width(weather_scroll, 1, 0);
    lv_obj_set_style_radius(weather_scroll, 8, 0);
    lv_obj_set_style_pad_all(weather_scroll, 8, 0);
    lv_obj_set_scroll_dir(weather_scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(weather_scroll, LV_SCROLLBAR_MODE_AUTO);

    weather_content = lv_label_create(weather_scroll);
    lv_obj_set_width(weather_content, 280);
    lv_label_set_long_mode(weather_content, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(weather_content, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(weather_content, lv_color_white(), 0);
    lv_label_set_text(weather_content, "点击右上角刷新，查询宁波今日天气。");
}

void ui_weather_show_loading(void)
{
    if (scr_weather == NULL || !lvgl_lock(-1)) {
        return;
    }
    lv_label_set_text(weather_status, "LOADING...");
    lv_obj_set_style_text_color(weather_status, lv_color_hex(0xFFC107), 0);
    lv_label_set_text(weather_content, "正在查询宁波今日天气...");
    lv_obj_update_layout(weather_scroll);
    lv_obj_scroll_to_y(weather_scroll, 0, LV_ANIM_OFF);
    lvgl_unlock();
}

void ui_weather_show_result(const char *text)
{
    if (scr_weather == NULL || !lvgl_lock(-1)) {
        return;
    }
    lv_label_set_text(weather_status, "OK");
    lv_obj_set_style_text_color(weather_status, lv_color_hex(0x00FF9C), 0);
    lv_label_set_text(weather_content, text ? text : "");
    lv_obj_update_layout(weather_scroll);
    lv_obj_scroll_to_y(weather_scroll, 0, LV_ANIM_OFF);
    lvgl_unlock();
}

void ui_weather_show_error(const char *error)
{
    if (scr_weather == NULL || !lvgl_lock(-1)) {
        return;
    }
    lv_label_set_text(weather_status, "ERROR");
    lv_obj_set_style_text_color(weather_status, lv_color_hex(0xFF5252), 0);
    lv_label_set_text(weather_content, error ? error : "天气查询失败");
    lv_obj_update_layout(weather_scroll);
    lv_obj_scroll_to_y(weather_scroll, 0, LV_ANIM_OFF);
    lvgl_unlock();
}

/* --------------------------- Touch calibration --------------------------- */
static void create_cal_screen(void)
{
    scr_cal = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr_cal, lv_color_hex(0x060A14), 0);
    lv_obj_set_style_bg_grad_color(scr_cal, lv_color_hex(0x0B1830), 0);
    lv_obj_set_style_bg_grad_dir(scr_cal, LV_GRAD_DIR_VER, 0);
    lv_obj_clear_flag(scr_cal, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(scr_cal, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr_cal, cal_screen_click_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *title = lv_label_create(scr_cal);
    lv_label_set_text(title, "触摸校准");
    lv_obj_set_style_text_font(title, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0x00E5FF), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 4);

    cal_instruction = lv_label_create(scr_cal);
    lv_label_set_text(cal_instruction, "第1/4点：点击左上角的 +");
    lv_obj_set_style_text_font(cal_instruction, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(cal_instruction, lv_color_hex(0x8A9AB8), 0);
    lv_obj_align(cal_instruction, LV_ALIGN_TOP_MID, 0, 26);

    cal_target = lv_obj_create(scr_cal);
    lv_obj_set_size(cal_target, 30, 30);
    lv_obj_set_pos(cal_target, TOUCH_CAL_LEFT - 15, TOUCH_CAL_TOP - 15);
    lv_obj_set_style_bg_opa(cal_target, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_color(cal_target, lv_color_hex(0x00E5FF), 0);
    lv_obj_set_style_border_width(cal_target, 2, 0);
    lv_obj_set_style_radius(cal_target, 6, 0);
    lv_obj_clear_flag(cal_target, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(cal_target, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *plus = lv_label_create(cal_target);
    lv_label_set_text(plus, "+");
    lv_obj_set_style_text_font(plus, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(plus, lv_color_hex(0x00E5FF), 0);
    lv_obj_center(plus);

    lv_obj_t *back = lv_btn_create(scr_cal);
    lv_obj_set_size(back, 80, 28);
    lv_obj_align(back, LV_ALIGN_BOTTOM_MID, 0, -4);
    lv_obj_t *back_lbl = lv_label_create(back);
    lv_label_set_text(back_lbl, LV_SYMBOL_LEFT " Back");
    lv_obj_center(back_lbl);
    lv_obj_add_event_cb(back, back_to_menu_cb, LV_EVENT_CLICKED, NULL);
}

/* ----------------------------- Audio test -------------------------------- */
static void create_audio_screen(void)
{
    scr_audio = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr_audio, lv_color_hex(0x060A14), 0);
    lv_obj_set_style_bg_grad_color(scr_audio, lv_color_hex(0x0B1830), 0);
    lv_obj_set_style_bg_grad_dir(scr_audio, LV_GRAD_DIR_VER, 0);
    lv_obj_clear_flag(scr_audio, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *back = lv_btn_create(scr_audio);
    lv_obj_set_size(back, 58, 30);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 4, 4);
    lv_obj_t *back_lbl = lv_label_create(back);
    lv_label_set_text(back_lbl, LV_SYMBOL_LEFT " Back");
    lv_obj_center(back_lbl);
    lv_obj_add_event_cb(back, back_to_menu_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *title = lv_label_create(scr_audio);
    lv_label_set_text(title, "音频测试");
    lv_obj_set_style_text_font(title, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0x00FF9C), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 9);

    lv_obj_t *hint = lv_label_create(scr_audio);
    lv_label_set_text(hint, "先播放测试音，然后对着麦克风说话 3 秒，\n录音会自动回放。");
    lv_obj_set_width(hint, 300);
    lv_label_set_long_mode(hint, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(hint, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(0x8FC2FF), 0);
    lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 40);

    audio_status_label = lv_label_create(scr_audio);
    lv_label_set_text(audio_status_label, "等待开始");
    lv_obj_set_style_text_font(audio_status_label, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(audio_status_label, lv_color_white(), 0);
    lv_obj_align(audio_status_label, LV_ALIGN_BOTTOM_MID, 0, -40);
}

void ui_audio_status(const char *text)
{
    if (scr_audio == NULL || !lvgl_lock(-1)) {
        return;
    }
    lv_label_set_text(audio_status_label, text ? text : "");
    lvgl_unlock();
}

/* ---------------------------- OTA upgrade -------------------------------- */
static void ota_progress_cb(int percent)
{
    if (!lvgl_lock(100)) {
        return;
    }
    if (ota_bar != NULL) {
        lv_bar_set_value(ota_bar, percent, LV_ANIM_OFF);
    }
    if (ota_status_label != NULL) {
        char buf[40];
        snprintf(buf, sizeof(buf), "写入 flash %d%%", percent);
        lv_label_set_text(ota_status_label, buf);
        lv_obj_set_style_text_color(ota_status_label, lv_color_hex(0xFFC107), 0);
    }
    lvgl_unlock();
}

static void ota_cloud_status_cb(ota_cloud_state_t state, const char *msg, int percent)
{
    if (scr_ota == NULL || !lvgl_lock(200)) {
        return;
    }
    if (ota_bar != NULL) {
        /* 只是检查版本时没有下载过程，进度条清零，别留下上次的 100%。 */
        if (state == OTA_CLOUD_CHECKING || state == OTA_CLOUD_UP_TO_DATE) {
            lv_bar_set_value(ota_bar, 0, LV_ANIM_OFF);
        }
        if (percent >= 0) {
            lv_bar_set_value(ota_bar, percent, LV_ANIM_OFF);
        }
    }
    if (ota_status_label != NULL && msg != NULL) {
        uint32_t color = 0x8FC2FF;
        if (state == OTA_CLOUD_ERROR) {
            color = 0xFF5252;
        } else if (state == OTA_CLOUD_UP_TO_DATE || state == OTA_CLOUD_DONE) {
            color = 0x00FF9C;
        } else if (state == OTA_CLOUD_DOWNLOADING || state == OTA_CLOUD_VERIFYING) {
            color = 0xFFC107;
        }
        lv_label_set_text(ota_status_label, msg);
        lv_obj_set_style_text_color(ota_status_label, lv_color_hex(color), 0);
    }
    lvgl_unlock();
}

static void ota_check_btn_cb(lv_event_t *e)
{
    esp_err_t err = ota_cloud_check_async();
    if (err == ESP_OK) {
        return;
    }
    if (!lvgl_lock(100)) {
        return;
    }
    if (ota_status_label != NULL) {
        lv_label_set_text(ota_status_label,
                          err == ESP_ERR_INVALID_STATE ? "已有升级任务在进行"
                                                       : "无法启动检查任务");
        lv_obj_set_style_text_color(ota_status_label, lv_color_hex(0xFF5252), 0);
    }
    lvgl_unlock();
}

/* 只取 URL 的 host 部分，屏幕上放不下整条地址。 */
static void url_host(const char *url, char *out, size_t out_size)
{
    const char *p = strstr(url, "://");
    p = (p != NULL) ? p + 3 : url;
    size_t i = 0;
    while (p[i] != '\0' && p[i] != '/' && i + 1 < out_size) {
        out[i] = p[i];
        i++;
    }
    out[i] = '\0';
}

static void create_ota_screen(void)
{
    scr_ota = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr_ota, lv_color_hex(0x060A14), 0);
    lv_obj_set_style_bg_grad_color(scr_ota, lv_color_hex(0x0B1830), 0);
    lv_obj_set_style_bg_grad_dir(scr_ota, LV_GRAD_DIR_VER, 0);
    lv_obj_clear_flag(scr_ota, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *back = lv_btn_create(scr_ota);
    lv_obj_set_size(back, 58, 30);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 4, 4);
    lv_obj_t *back_lbl = lv_label_create(back);
    lv_label_set_text(back_lbl, LV_SYMBOL_LEFT " Back");
    lv_obj_center(back_lbl);
    lv_obj_add_event_cb(back, back_to_menu_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *title = lv_label_create(scr_ota);
    lv_label_set_text(title, "系统升级");
    lv_obj_set_style_text_font(title, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0x00E5FF), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 9);

    ota_ver_label = lv_label_create(scr_ota);
    lv_label_set_text(ota_ver_label, "版本 -");
    lv_obj_set_style_text_font(ota_ver_label, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(ota_ver_label, lv_color_hex(0x8FC2FF), 0);
    lv_obj_align(ota_ver_label, LV_ALIGN_TOP_MID, 0, 38);

    ota_info_label = lv_label_create(scr_ota);
    lv_label_set_text(ota_info_label, "-");
    lv_obj_set_width(ota_info_label, 300);
    lv_label_set_long_mode(ota_info_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(ota_info_label, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(ota_info_label, lv_color_hex(0x8A9AB8), 0);
    lv_obj_set_style_text_align(ota_info_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(ota_info_label, LV_ALIGN_TOP_MID, 0, 60);

    lv_obj_t *check_btn = lv_btn_create(scr_ota);
    lv_obj_set_size(check_btn, 132, 34);
    lv_obj_align(check_btn, LV_ALIGN_TOP_MID, 0, 104);
    lv_obj_set_style_bg_color(check_btn, lv_color_hex(0x1E5AA8), 0);
    lv_obj_set_style_radius(check_btn, 8, 0);
    lv_obj_add_event_cb(check_btn, ota_check_btn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *check_lbl = lv_label_create(check_btn);
    lv_label_set_text(check_lbl, LV_SYMBOL_DOWNLOAD " 检查更新");
    lv_obj_set_style_text_font(check_lbl, &lv_font_cjk_16, 0);
    lv_obj_center(check_lbl);

    ota_bar = lv_bar_create(scr_ota);
    lv_obj_set_size(ota_bar, 280, 10);
    lv_obj_align(ota_bar, LV_ALIGN_BOTTOM_MID, 0, -46);
    lv_bar_set_range(ota_bar, 0, 100);
    lv_bar_set_value(ota_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(ota_bar, lv_color_hex(0x16233D), LV_PART_MAIN);
    lv_obj_set_style_bg_color(ota_bar, lv_color_hex(0x00E5FF), LV_PART_INDICATOR);
    lv_obj_set_style_radius(ota_bar, 5, LV_PART_MAIN);
    lv_obj_set_style_radius(ota_bar, 5, LV_PART_INDICATOR);

    ota_status_label = lv_label_create(scr_ota);
    lv_label_set_text(ota_status_label, "点击检查更新，或浏览器访问 /ota");
    lv_obj_set_style_text_font(ota_status_label, &lv_font_cjk_16, 0);
    lv_obj_set_style_text_color(ota_status_label, lv_color_hex(0x8FC2FF), 0);
    lv_obj_align(ota_status_label, LV_ALIGN_BOTTOM_MID, 0, -16);

    ota_cloud_set_status_cb(ota_cloud_status_cb);
}

void ui_ota_show(void)
{
    if (!lvgl_lock(-1)) {
        return;
    }

    voice_assistant_abort();
    audio_app_stop();
    app_mode = APP_MODE_MENU;
    lv_scr_load(scr_ota);
    lv_obj_invalidate(scr_ota);

    char buf[64];
    snprintf(buf, sizeof(buf), "v%s   %s", ota_app_version(), ota_app_partition_name());
    lv_label_set_text(ota_ver_label, buf);

    wifi_app_status_t st;
    wifi_app_get_status(&st);

    char host[64] = "未配置";
    char info[128];
    if (ota_cloud_url_configured()) {
        url_host(ota_cloud_url(), host, sizeof(host));
    }
    if (st.connected) {
        snprintf(info, sizeof(info), "云端 %s\n局域网 %s/ota", host, st.ip);
        lv_obj_set_style_text_color(ota_info_label, lv_color_hex(0x8A9AB8), 0);
    } else {
        snprintf(info, sizeof(info), "云端 %s\n局域网 未连接 WiFi", host);
        lv_obj_set_style_text_color(ota_info_label, lv_color_hex(0x8A9AB8), 0);
    }
    lv_label_set_text(ota_info_label, info);

    /* 升级任务在跑的时候别把进度和状态清掉。 */
    if (ota_cloud_busy()) {
        lvgl_unlock();
        return;
    }

    lv_bar_set_value(ota_bar, 0, LV_ANIM_OFF);
    if (!st.connected) {
        lv_label_set_text(ota_status_label, "请先连接 WiFi");
        lv_obj_set_style_text_color(ota_status_label, lv_color_hex(0xFF5252), 0);
    } else if (!ota_cloud_url_configured()) {
        lv_label_set_text(ota_status_label, "云端地址未配置，请到 /ota 填写");
        lv_obj_set_style_text_color(ota_status_label, lv_color_hex(0xFFC107), 0);
    } else {
        lv_label_set_text(ota_status_label, "点击检查更新，或浏览器访问 /ota");
        lv_obj_set_style_text_color(ota_status_label, lv_color_hex(0x8FC2FF), 0);
    }

    lvgl_unlock();
}

/* ------------------------- Camera overlay bitmap ------------------------- */
static void create_camera_back_bitmap(void)
{
    cam_back_buf = heap_caps_malloc(UI_CAM_BTN_W * UI_CAM_BTN_H * sizeof(lv_color_t), MALLOC_CAP_DMA);
    if (cam_back_buf == NULL) {
        return;
    }

    lv_obj_t *canvas = lv_canvas_create(lv_scr_act());
    lv_canvas_set_buffer(canvas, cam_back_buf, UI_CAM_BTN_W, UI_CAM_BTN_H, LV_IMG_CF_TRUE_COLOR);
    lv_canvas_fill_bg(canvas, lv_color_hex(0x1F5FA8), LV_OPA_COVER);

    lv_draw_rect_dsc_t rect;
    lv_draw_rect_dsc_init(&rect);
    rect.bg_opa = LV_OPA_TRANSP;
    rect.border_width = 2;
    rect.border_color = lv_color_white();
    rect.radius = 5;
    lv_canvas_draw_rect(canvas, 1, 1, UI_CAM_BTN_W - 2, UI_CAM_BTN_H - 2, &rect);

    lv_draw_label_dsc_t label;
    lv_draw_label_dsc_init(&label);
    label.color = lv_color_white();
    label.font = &lv_font_montserrat_14;
    label.align = LV_TEXT_ALIGN_CENTER;
    lv_canvas_draw_text(canvas, 0, 8, UI_CAM_BTN_W, &label, "Back");

    lv_obj_del(canvas);
}

static void create_camera_shutter_bitmap(void)
{
    cam_shutter_buf = heap_caps_malloc(UI_CAM_SHUTTER_W * UI_CAM_SHUTTER_H * sizeof(lv_color_t),
                                       MALLOC_CAP_DMA);
    if (cam_shutter_buf == NULL) {
        return;
    }

    lv_obj_t *canvas = lv_canvas_create(lv_scr_act());
    lv_canvas_set_buffer(canvas, cam_shutter_buf, UI_CAM_SHUTTER_W, UI_CAM_SHUTTER_H,
                         LV_IMG_CF_TRUE_COLOR);
    lv_canvas_fill_bg(canvas, lv_color_hex(0x00A8FF), LV_OPA_COVER);

    lv_draw_rect_dsc_t rect;
    lv_draw_rect_dsc_init(&rect);
    rect.bg_opa = LV_OPA_TRANSP;
    rect.border_width = 2;
    rect.border_color = lv_color_white();
    rect.radius = 8;
    lv_canvas_draw_rect(canvas, 1, 1, UI_CAM_SHUTTER_W - 2, UI_CAM_SHUTTER_H - 2, &rect);

    lv_draw_label_dsc_t label;
    lv_draw_label_dsc_init(&label);
    label.color = lv_color_white();
    label.font = &lv_font_cjk_16;
    label.align = LV_TEXT_ALIGN_CENTER;
    lv_canvas_draw_text(canvas, 0, 10, UI_CAM_SHUTTER_W, &label, "拍照");

    lv_obj_del(canvas);
}

const void *ui_camera_back_bitmap(void)
{
    return cam_back_buf;
}

bool ui_camera_back_hit(uint16_t x, uint16_t y)
{
    // A few pixels of slop make the small overlay button easier to hit.
    const int32_t slop = 6;
    return ((int32_t)x >= UI_CAM_BTN_X - slop) &&
           ((int32_t)x < UI_CAM_BTN_X + UI_CAM_BTN_W + slop) &&
           ((int32_t)y >= UI_CAM_BTN_Y - slop) &&
           ((int32_t)y < UI_CAM_BTN_Y + UI_CAM_BTN_H + slop);
}

const void *ui_camera_shutter_bitmap(void)
{
    return cam_shutter_buf;
}

bool ui_camera_shutter_hit(uint16_t x, uint16_t y)
{
    const int32_t slop = 6;
    return ((int32_t)x >= UI_CAM_SHUTTER_X - slop) &&
           ((int32_t)x < UI_CAM_SHUTTER_X + UI_CAM_SHUTTER_W + slop) &&
           ((int32_t)y >= UI_CAM_SHUTTER_Y - slop) &&
           ((int32_t)y < UI_CAM_SHUTTER_Y + UI_CAM_SHUTTER_H + slop);
}

/* ----------------------------- Public API -------------------------------- */
void ui_init(void)
{
    create_menu_screen();
    create_wifi_screen();
    create_wifi_pw_screen();
    create_ai_screen();
    create_ai_settings_screen();
    create_weather_screen();
    create_cal_screen();
    create_audio_screen();
    create_ota_screen();
    ota_app_set_progress_cb(ota_progress_cb);
    create_camera_back_bitmap();
    create_camera_shutter_bitmap();
    lv_scr_load(scr_menu);

    lv_timer_create(menu_status_timer_cb, 1000, NULL);
    lv_timer_create(menu_click_timer_cb, 30, NULL);
    menu_status_timer_cb(NULL);
}

void ui_show_menu(void)
{
    if (!lvgl_lock(-1)) {
        return;
    }
    voice_assistant_abort();
    audio_app_stop();
    app_mode = APP_MODE_MENU;
    lv_scr_load(scr_menu);
    // While the camera preview was running, frames were written directly to
    // the panel, bypassing LVGL.  LVGL therefore thinks the menu is still
    // shown and will not repaint it when we "load" the same screen again.
    // Invalidate the whole screen to force a full refresh.
    lv_obj_invalidate(scr_menu);
    lvgl_unlock();
}
