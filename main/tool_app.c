#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include "audio_app.h"
#include "lcd.h"
#include "ui.h"
#include "timer_app.h"
#include "tool_app.h"

static bool contains(const char *text, const char *word)
{
    return strstr(text, word) != NULL;
}

static int parse_digits(const char *text)
{
    for (const char *p = text; *p; p++) {
        if (isdigit((unsigned char)*p)) {
            int value = 0;
            while (isdigit((unsigned char)*p)) {
                value = value * 10 + (*p - '0');
                p++;
            }
            return value;
        }
    }
    return -1;
}

static int chinese_digit(const char *text)
{
    static const char *digits[] = {
        "零", "一", "二", "两", "三", "四", "五", "六", "七", "八", "九"
    };
    static const int values[] = {0, 1, 2, 2, 3, 4, 5, 6, 7, 8, 9};

    for (int i = 0; i < 11; i++) {
        if (strstr(text, digits[i]) != NULL) {
            return values[i];
        }
    }
    if (strstr(text, "十") != NULL) {
        return 10;
    }
    return -1;
}

static int parse_duration(const char *text)
{
    int value = parse_digits(text);
    if (value < 0) {
        if (contains(text, "半") && contains(text, "小时")) {
            return 1800;
        }
        value = chinese_digit(text);
    }
    if (value <= 0) {
        return -1;
    }

    if (contains(text, "小时") || contains(text, "钟头")) {
        return value * 3600;
    }
    if (contains(text, "分钟") || contains(text, "分")) {
        return value * 60;
    }
    if (contains(text, "秒")) {
        return value;
    }
    return value * 60;
}

static tool_result_t handle_volume(const char *text)
{
    tool_result_t r = {0};
    int volume = audio_app_get_volume();
    int number = parse_digits(text);

    if (contains(text, "静音")) {
        volume = 0;
    } else if (contains(text, "最大") || contains(text, "满音量")) {
        volume = 100;
    } else if (contains(text, "大一点") || contains(text, "大声") ||
               contains(text, "调大") || contains(text, "太小")) {
        volume += 10;
    } else if (contains(text, "小一点") || contains(text, "小声") ||
               contains(text, "调小") || contains(text, "太大")) {
        volume -= 10;
    } else if (number >= 0 && number <= 100) {
        volume = number;
    }

    if (volume < 0) {
        volume = 0;
    }
    if (volume > 100) {
        volume = 100;
    }

    audio_app_set_volume(volume);
    audio_app_save_volume();

    if (lvgl_lock(-1)) {
        ui_ai_set_volume(volume);
        lvgl_unlock();
    }

    r.handled = true;
    r.speak = volume > 0;
    snprintf(r.reply, sizeof(r.reply), "音量已调到 %d%%", volume);
    return r;
}

static tool_result_t handle_timer(const char *text)
{
    tool_result_t r = {0};
    int seconds = parse_duration(text);

    if (seconds <= 0) {
        r.handled = true;
        r.speak = true;
        memcpy(r.reply, "请说清楚要定时多久，例如五分钟",
               sizeof("请说清楚要定时多久，例如五分钟"));
        return r;
    }

    if (seconds > 86400) {
        seconds = 86400;
    }

    if (!timer_app_start(seconds, text)) {
        r.handled = true;
        r.speak = true;
        memcpy(r.reply, "定时器启动失败", sizeof("定时器启动失败"));
        return r;
    }

    r.handled = true;
    r.speak = true;
    if (seconds % 3600 == 0) {
        snprintf(r.reply, sizeof(r.reply), "好的，%d 小时后提醒你", seconds / 3600);
    } else if (seconds % 60 == 0) {
        snprintf(r.reply, sizeof(r.reply), "好的，%d 分钟后提醒你", seconds / 60);
    } else {
        snprintf(r.reply, sizeof(r.reply), "好的，%d 秒后提醒你", seconds);
    }
    return r;
}

tool_result_t tool_app_try_handle(const char *text)
{
    tool_result_t r = {0};
    if (text == NULL || text[0] == '\0') {
        return r;
    }

    if (contains(text, "拍照") || contains(text, "拍张") || contains(text, "识图") ||
        contains(text, "看看这是什么") || contains(text, "看一下这是什么")) {
        r.handled = true;
        r.photo = true;
        memcpy(r.reply, "正在拍照识别", sizeof("正在拍照识别"));
        return r;
    }

    if (contains(text, "定时") || contains(text, "提醒") || contains(text, "闹钟")) {
        return handle_timer(text);
    }

    if (contains(text, "音量") || contains(text, "声音") ||
        contains(text, "静音") || contains(text, "大声") || contains(text, "小声") ||
        contains(text, "调大") || contains(text, "调小")) {
        return handle_volume(text);
    }

    return r;
}
