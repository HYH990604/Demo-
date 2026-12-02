#!/usr/bin/env python3
"""Generate docs/architecture-overview.png for esp32_cam_video.

Run with:  python docs/make_architecture_diagram.py
Requires:  matplotlib, Microsoft YaHei (ships with Windows)
"""

from pathlib import Path

import matplotlib
matplotlib.use("Agg")
import matplotlib.font_manager as fm
import matplotlib.pyplot as plt
from matplotlib.patches import FancyArrowPatch, FancyBboxPatch

# --------------------------------------------------------------------------- #
# Fonts / palette
# --------------------------------------------------------------------------- #
for candidate in ("C:/Windows/Fonts/msyh.ttc", "C:/Windows/Fonts/msyhbd.ttc"):
    if Path(candidate).exists():
        fm.fontManager.addfont(candidate)

plt.rcParams["font.family"] = "Microsoft YaHei"
plt.rcParams["axes.unicode_minus"] = False

TEXT = "#0F172A"
SUB = "#64748B"
MUTED = "#94A3B8"
ARROW = "#94A3B8"
WHITE = "#FFFFFF"

L1 = dict(color="#0369A1", bg="#F0F9FF", border="#BAE6FD")
L2 = dict(color="#6D28D9", bg="#F5F3FF", border="#DDD6FE")
L3 = dict(color="#047857", bg="#ECFDF5", border="#A7F3D0")
L4 = dict(color="#475569", bg="#F1F5F9", border="#CBD5E1")
EXT = dict(color="#C2410C", bg="#FFF7ED", border="#FED7AA")

W, H = 1600, 1120

# --------------------------------------------------------------------------- #
# Drawing helpers
# --------------------------------------------------------------------------- #
fig = plt.figure(figsize=(16, 11.2), dpi=160)
ax = fig.add_axes([0, 0, 1, 1])
ax.set_xlim(0, W)
ax.set_ylim(H, 0)          # y grows downwards, like a document
ax.set_aspect("equal")
ax.axis("off")


def rbox(x, y, w, h, fc, ec, lw=1.0, r=10, z=1):
    ax.add_patch(FancyBboxPatch(
        (x, y), w, h, boxstyle=f"round,pad=0,rounding_size={r}",
        linewidth=lw, facecolor=fc, edgecolor=ec, zorder=z))


def label(x, y, s, size=10, color=TEXT, weight="normal",
          ha="left", va="top", z=6, style="normal"):
    ax.text(x, y, s, fontsize=size, color=color, fontweight=weight,
            ha=ha, va=va, zorder=z, fontstyle=style)


def arrow(x1, y1, x2, y2, color=ARROW, lw=1.4, ms=11, ls="-", z=6):
    ax.add_patch(FancyArrowPatch(
        (x1, y1), (x2, y2), arrowstyle="-|>", mutation_scale=ms,
        linewidth=lw, color=color, linestyle=ls,
        shrinkA=0, shrinkB=0, zorder=z))


def layer(x, y, w, h, spec, number, title, note):
    rbox(x, y, w, h, spec["bg"], spec["border"], 1.1, 12, 2)
    rbox(x + 14, y + 12, 5, 22, spec["color"], spec["color"], 0, 2.5, 3)
    label(x + 28, y + 11, f"{number}  {title}", 13.5, spec["color"], "bold")
    label(x + w - 16, y + 15, note, 9.2, MUTED, ha="right")


def module(x, y, w, h, title, lines, accent):
    rbox(x, y, w, h, WHITE, "#DCE6F0", 0.9, 8, 4)
    rbox(x + 10, y + 13, 4, 15, accent, accent, 0, 2, 5)
    label(x + 20, y + 10, title, 11, TEXT, "bold")
    for i, line in enumerate(lines):
        label(x + 12, y + 33 + i * 16, line, 8.7, SUB)


def card(x, y, w, h, spec, title, lines, title_size=11.5):
    rbox(x, y, w, h, spec["bg"], spec["border"], 1.0, 10, 2)
    rbox(x + 12, y + 12, 4, 17, spec["color"], spec["color"], 0, 2, 3)
    label(x + 22, y + 9, title, title_size, spec["color"], "bold")
    for i, line in enumerate(lines):
        label(x + 14, y + 36 + i * 17, line, 8.7, SUB)


# --------------------------------------------------------------------------- #
# Header
# --------------------------------------------------------------------------- #
label(60, 36, "ESP32-S3 AI 相机 · 软件架构", 24, TEXT, "bold")
label(60, 82,
      "esp32_cam_video  ·  ESP-IDF 6.0.2  ·  FreeRTOS  ·  LVGL 8.3  ·  "
      "22 个 C 模块 / 约 7.3k 行",
      10.5, SUB)

# --------------------------------------------------------------------------- #
# Device frame
# --------------------------------------------------------------------------- #
rbox(50, 118, 1180, 902, "#F8FAFC", "#CBD5E1", 1.2, 18, 1)
label(70, 126, "ESP32-S3 设备  ·  双核 240 MHz  ·  16 MB Flash（双 4 MB OTA + 4 MB SPIFFS）  ·  "
               "8 MB PSRAM  ·  FreeRTOS 100 Hz", 10, SUB, "bold")

# --------------------------------------------------------------------------- #
# Layer 1 — application
# --------------------------------------------------------------------------- #
layer(70, 152, 1140, 240, L1, "①", "应用 / 交互层",
      "UI · 业务编排 · 配置")
module(90, 200, 266, 80, "ui.c",
       ["LVGL 页面 · 事件 · 导航", "聊天流式渲染 · 系统升级页"], L1["color"])
module(368, 200, 266, 80, "voice_assistant.c",
       ["语音 / 识图 / OCR 编排", "代际号取消 · 句子级 TTS"], L1["color"])
module(646, 200, 266, 80, "file_upload.c",
       ["HTTP :80 上传服务", "SPIFFS + Files API"], L1["color"])
module(924, 200, 266, 80, "ota_app.c",
       ["A/B 无线上传固件升级", "校验 · 切槽 · 回滚"], L1["color"])

row2 = [
    (90, 208, "tool_app.c", ["本地意图路由", "音量 / 定时 / 拍照"]),
    (310, 208, "weather_app.c", ["Open-Meteo 天气", "宁波固定坐标"]),
    (530, 200, "timer_app.c", ["单次定时器", "到点蜂鸣 + 提示"]),
    (742, 200, "wifi_app.c", ["扫描 / 连接 / 重连", "凭据存 NVS"]),
    (954, 228, "ai_settings.c", ["联网 / OCR / 文件开关", "持久化到 NVS"]),
]
for x, w, title, lines in row2:
    module(x, 294, w, 80, title, lines, L1["color"])

# --------------------------------------------------------------------------- #
# Layer 2 — cloud clients
# --------------------------------------------------------------------------- #
layer(70, 418, 1140, 225, L2, "②", "云服务客户端层",
      "HTTP/HTTPS · JSON · SSE · multipart")
l2_row1 = [
    (90, 290, "ai_client.c", ["Chat SSE · 联网搜索", "3 轮历史 · 文件输入"]),
    (392, 260, "deepseek_voice.c", ["ASR 16k WAV", "TTS 24k PCM 流式"]),
    (664, 240, "deepseek_ocr.c", ["图片 → 文字", "OCR 接口"]),
    (916, 270, "deepseek_vision.c", ["图片理解", "base64 + Chat"]),
]
for x, w, title, lines in l2_row1:
    module(x, 462, w, 76, title, lines, L2["color"])

l2_row2 = [
    (90, 340, "text_sanitize.c", ["字库不支持字符 → ASCII/中文", "去除 emoji / 控制字符"]),
    (442, 320, "net_cancel.c", ["在途 HTTP 请求取消", "Back 时直接断开 socket"]),
    (774, 412, "time_app.c", ["SNTP 对时（阿里 / 国内源）", "生成 latest_reminder 日期"]),
]
for x, w, title, lines in l2_row2:
    module(x, 552, w, 76, title, lines, L2["color"])

# --------------------------------------------------------------------------- #
# Layer 3 — BSP / media
# --------------------------------------------------------------------------- #
layer(70, 669, 1140, 160, L3, "③", "板级 / 媒体层",
      "SPI · I2S · PDM · DVP")
l3 = [
    (90, 330, "lcd.c", ["ILI9341 SPI2 · XPT2046 SPI3", "LVGL 移植 · 直刷 · 触摸校准"]),
    (432, 280, "camera.c", ["DVP 8bit · RGB565 QVGA", "PSRAM 双缓冲 + 互斥锁"]),
    (724, 300, "audio_app.c", ["PDM 16k 录音", "I2S 播放 · 音量 NVS"]),
    (1036, 152, "led.c", ["GPIO43", "暂未调用"]),
]
for x, w, title, lines in l3:
    module(x, 715, w, 82, title, lines, L3["color"])

# --------------------------------------------------------------------------- #
# Layer 4 — system
# --------------------------------------------------------------------------- #
layer(70, 855, 1140, 145, L4, "④", "系统与组件层",
      "ESP-IDF · FreeRTOS · LVGL")
l4 = [
    (90, 360, "ESP-IDF 6.0.2", ["Wi-Fi · lwIP · HTTP client/server", "SPI · I2S · NVS · SPIFFS · SNTP"]),
    (462, 260, "FreeRTOS", ["任务 · 队列 · 信号量", "事件组 · 任务通知"]),
    (734, 230, "LVGL 8.3", ["控件 · 16px CJK 字库", "脏区刷新"]),
    (976, 212, "esp32-camera", ["esp_jpeg", "DVP 驱动"]),
]
for x, w, title, lines in l4:
    module(x, 899, w, 82, title, lines, L4["color"])

# --------------------------------------------------------------------------- #
# Inter-layer arrows
# --------------------------------------------------------------------------- #
for x in (340, 860):
    arrow(x, 416, x, 394)   # L1 -> L2
    arrow(x, 667, x, 645)   # L2 -> L3
    arrow(x, 853, x, 831)   # L3 -> L4

# --------------------------------------------------------------------------- #
# External panel
# --------------------------------------------------------------------------- #
label(1262, 126, "外部服务 · 持久化 · 运行时", 12, SUB, "bold")

card(1262, 190, 288, 118, EXT, "浏览器（局域网）",
     ["HTTP :80 · /upload 文件上传",
      "HTTP :80 · /ota 固件升级",
      "上传 → Files API → file_id",
      "GET /photo.jpg 最近原图"])

card(1262, 318, 288, 140, EXT, "Flash 16 MB · A/B 双槽",
     ["otadata @0xf000 · 启动槽指针",
      "ota_0 @0x20000 · 4 MB",
      "ota_1 @0x420000 · 4 MB",
      "storage @0x820000 · 4 MB"])

card(1262, 470, 288, 150, EXT, "云端 API（HTTPS）",
     ["DeepSeek · Chat SSE / ASR / TTS",
      "DeepSeek · OCR / Vision / Files",
      "Open-Meteo · 天气 JSON（免 Key）",
      "SNTP · ntp.aliyun.com / 国内源",
      "TLS · esp_crt_bundle 证书包"])

card(1262, 640, 288, 150, EXT, "本地持久化",
     ["NVS · WiFi / 音量 / AI 开关",
      "NVS · 触摸四角校准值",
      "NVS · 当前/备用启动槽（otadata）",
      "SPIFFS · upload.bin / last_photo.jpg"])

card(1262, 810, 288, 160, EXT, "运行时要点",
     ["Core 0 · UI / 网络 / 协议栈",
      "Core 1 · camera 图像采集",
      "lvgl_mux 递归锁 · camera_lock",
      "取消 · s_cancel + 代际号",
      "大缓冲 PSRAM 优先，失败回退"])

# file_upload -> browser
arrow(1190, 250, 1258, 250, color=EXT["color"], lw=1.5)
label(1224, 231, "HTTP :80", 8.2, EXT["color"], ha="center")

# cloud-client layer -> cloud API
arrow(1210, 545, 1258, 545, color=EXT["color"], lw=1.5)
label(1234, 526, "HTTPS", 8.2, EXT["color"], ha="center")

# --------------------------------------------------------------------------- #
# Footer
# --------------------------------------------------------------------------- #
label(60, 1034,
      "数据流：UI / 语音 → 云服务客户端 → DeepSeek；相机预览绕过 LVGL，"
      "由 camera 任务直刷面板",
      9.2, SUB)
label(60, 1056,
      "并发：LVGL 递归锁 · 相机互斥锁 · 取消代际号 · 大缓冲 PSRAM 优先",
      9.2, SUB)
label(60, 1078,
      "升级：浏览器 POST /ota/upload → 写入空闲槽 → 切 otadata → 重启 → "
      "10 秒内正常则标记有效，启动失败下次上电自动回滚",
      9.2, SUB)

out = Path(__file__).with_name("architecture-overview.png")
fig.savefig(out, dpi=160, facecolor="white")
print(f"wrote {out}")
