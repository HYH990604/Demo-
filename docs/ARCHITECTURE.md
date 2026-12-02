# ESP32-S3 AI 相机 —— 软件架构

> 对象：`esp32_cam_video`（ESP32-S3 + ILI9341 + XPT2046 + DVP 摄像头 + PDM 麦克风 + I2S 功放）
> 代码规模：`main/` 下 22 个 C 模块，约 7.3k 行（不含 6.2MB 的 `font_cjk_16.c` 字库）
> 文中所有模块名、任务名、函数名均来自当前源码。

![ESP32-S3 AI 相机软件架构总览](architecture-overview.png)

> 上图由 `docs/make_architecture_diagram.py` 生成；模块或分层调整后重新运行该脚本即可更新。
> 下文给出可编辑的 Mermaid 分图与细节说明。

---

## 0. 一页总览

```text
┌─────────────────────────────── 应用 / 交互层 ───────────────────────────────┐
│  ui.c  菜单 · 摄像头 · WiFi · 天气 · 校准 · 音频 · AI 对话 · 系统升级        │
│  voice_assistant.c  语音/视觉/OCR 编排      tool_app.c  本地意图路由         │
│  weather_app.c  timer_app.c  file_upload.c  ota_app.c  wifi_app.c           │
│  ai_settings.c                                                              │
└───────────────┬──────────────────────────────────────────────┬───────────────┘
                │                                              │
┌───────────────▼──────────────────────────────┐ ┌─────────────▼───────────────┐
│ 云服务客户端层                                │ │ 板级 / 媒体层                │
│  ai_client.c        Chat + 联网搜索 + 历史    │ │  lcd.c      面板/触摸/LVGL   │
│  deepseek_voice.c   ASR + TTS                 │ │  camera.c   DVP 采集+锁      │
│  deepseek_ocr.c     OCR                       │ │  audio_app.c PDM 录 / I2S 放 │
│  deepseek_vision.c  图像理解                  │ │  led.c      GPIO43（未调用） │
│  text_sanitize.c   字体字符清洗               │ │                              │
│  net_cancel.c      请求取消   time_app.c SNTP │ │                              │
└───────────────┬──────────────────────────────┘ └─────────────┬───────────────┘
                └───────────────────┬──────────────────────────┘
                  ESP-IDF 6.0.2 + FreeRTOS + LVGL 8.3 + esp32-camera
```

运行平台：`esp32s3`，双核 240 MHz，16 MB Flash（`ota_0` 4 MB + `ota_1` 4 MB + SPIFFS 4 MB，A/B 双槽），Octal PSRAM 80 MHz，FreeRTOS 100 Hz。

---

## 1. 系统上下文

```mermaid
flowchart LR
    U["用户<br/>触摸 / 语音"]

    subgraph DEV["ESP32-S3 设备"]
        direction TB
        CAM["DVP 摄像头<br/>RGB565 QVGA · 2 帧缓冲"]
        LCD["ILI9341 TFT 2.8 寸<br/>SPI2 · 320x240 · 横屏"]
        TP["XPT2046 触摸<br/>SPI3 · 独立总线"]
        MIC["PDM 麦克风 LMD2718<br/>GPIO39 / GPIO40"]
        AMP["I2S 功放 NS4168<br/>GPIO19 / 20 / 38"]
        LED["LED<br/>GPIO43"]
        STA["Wi-Fi STA<br/>DHCP"]
    end

    subgraph CLOUD["云端 / 局域网服务"]
        DS["DeepSeek API<br/>chat/completions · asr · tts · ocr · files"]
        OM["Open-Meteo<br/>天气（免 Key）"]
        NTP["SNTP<br/>ntp.aliyun.com 等"]
        BR["手机 / 电脑浏览器<br/>文件上传页"]
    end

    U -->|"触摸"| TP
    U -->|"说话"| MIC
    U -->|"听"| AMP
    TP --> LCD
    CAM --> LCD
    STA -->|"HTTPS"| DS
    STA -->|"HTTPS"| OM
    STA -->|"UDP 123"| NTP
    BR -->|"HTTP :80"| STA
```

端口与总线：

| 外设 | 接口 | 关键参数 |
| --- | --- | --- |
| ILI9341 | SPI2，40 MHz | 240x320 物理，`swap_xy` 后 320x240 |
| XPT2046 | SPI3，独立 CS/CLK/MOSI/MISO | 四角校准，结果存 `touch_cal` |
| 摄像头 | DVP 8 bit + SCCB(I2C1) | `PIXFORMAT_RGB565`、`FRAMESIZE_QVGA`、PSRAM 双缓冲 |
| 麦克风 | PDM RX | 16 kHz / 16 bit / 单声道 |
| 功放 | I2S STD TX | 16 kHz（录音回放）或 24 kHz（TTS） |

---

## 2. 分层架构

```mermaid
flowchart TB
    subgraph APP["① 应用 / 交互层"]
        UI["ui.c<br/>LVGL 页面 · 事件 · 导航"]
        VA["voice_assistant.c<br/>语音 / 识图 / OCR 编排"]
        TOOL["tool_app.c<br/>音量 / 定时器 / 拍照意图"]
        AIAPP["ai_app.c<br/>文本问答队列（当前无调用方）"]
        WEA["weather_app.c<br/>天气查询"]
        TIMER["timer_app.c<br/>单次定时器"]
        UPLOAD["file_upload.c<br/>HTTP 上传 + Files API"]
        OTA["ota_app.c<br/>A/B 固件升级 · 回滚"]
        WIFI["wifi_app.c<br/>扫描 / 连接 / 凭据"]
        SET["ai_settings.c<br/>联网/OCR/文件开关"]
    end

    subgraph SVC["② 云服务客户端层"]
        AIC["ai_client.c<br/>Chat SSE · 联网搜索 · 3 轮历史 · 文件"]
        VOICE["deepseek_voice.c<br/>ASR · TTS（PCM 流）"]
        OCR["deepseek_ocr.c<br/>OCR"]
        VIS["deepseek_vision.c<br/>base64 图像理解"]
        SAN["text_sanitize.c<br/>字符映射 / 去 emoji"]
        CANCEL["net_cancel.c<br/>socket 级取消"]
        TIME["time_app.c<br/>SNTP 对时 + 日期提醒"]
    end

    subgraph BSP["③ 板级 / 媒体层"]
        LCD["lcd.c<br/>面板 · 触摸 · LVGL 移植 · 校准"]
        CAM["camera/camera.c<br/>相机初始化 + 互斥锁"]
        AUD["audio_app.c<br/>PDM 录音 · I2S 播放 · 音量 NVS"]
        LED["led/led.c<br/>GPIO43"]
    end

    subgraph SYS["④ 系统与组件层"]
        IDF["ESP-IDF 6.0.2<br/>Wi-Fi · lwIP · HTTP client/server · SPI · I2S · NVS · SPIFFS · SNTP"]
        RTOS["FreeRTOS<br/>任务 · 队列 · 信号量 · 事件组"]
        LVGL["LVGL 8.3<br/>控件 · 16px CJK 字库"]
        CAMDRV["esp32-camera · esp_jpeg"]
    end

    UI --> VA
    UI --> WIFI
    UI --> WEA
    UI --> AUD
    UI --> SET
    UI --> SAN
    UI --> LCD
    UI --> OTA

    VA --> AIC
    VA --> VOICE
    VA --> OCR
    VA --> VIS
    VA --> TOOL
    VA --> AUD
    VA --> CAM
    VA --> CANCEL

    TOOL --> TIMER
    TOOL --> AUD
    TOOL --> UI

    UPLOAD --> AIC
    UPLOAD --> SET
    OTA --> UPLOAD
    WEA --> UI
    TIMER --> AUD
    TIMER --> UI

    AIC --> WIFI
    AIC --> TIME
    AIC --> CANCEL
    VOICE --> AUD
    VOICE --> SAN
    OCR --> CANCEL
    VIS --> CANCEL

    APP --> SYS
    BSP --> SYS
```

各模块职责与规模：

| 模块 | 行数 | 职责 |
| --- | ---: | --- |
| `main.c` | 230 | 初始化顺序、相机预览任务、摄像头覆盖层触摸任务、OTA 启动确认 |
| `ui.c` | 1764 | 全部 LVGL 页面、事件回调、聊天流式渲染、WiFi/天气/校准/升级页交互 |
| `lcd.c` | 452 | SPI 面板与触摸驱动、LVGL 移植、直接位图刷屏、触摸校准持久化 |
| `voice_assistant.c` | 876 | 录音→ASR→工具→LLM→分句 TTS 的流水线；识图/OCR 任务；取消与代际号 |
| `ai_client.c` | 559 | DeepSeek Chat 请求构造、SSE 解析、3 轮历史、联网搜索、文件输入 |
| `file_upload.c` | 429 | HTTP 服务器（`/`、`/upload`、`/photo.jpg`，并挂载 OTA 路由）、SPIFFS、Files API |
| `ota_app.c` | 371 | `esp_ota_ops` 流式写入、`/ota` 页面与上传接口、切槽、有效性确认与回滚 |
| `ota_cloud.c` | 700 | 云端拉取升级：manifest 解析、版本比较、HTTPS 流式下载、SHA-256 校验（详见 `OTA_CLOUD.md`） |
| `audio_app.c` | 440 | PDM 录音、I2S 播放、流式播放、软件音量、提示音 |
| `deepseek_voice.c` | 462 | ASR（WAV multipart）、TTS（PCM 边收边播） |
| `deepseek_ocr.c` / `deepseek_vision.c` | 303 / 300 | OCR、图像描述（均走 `deepseek-flash`） |
| `wifi_app.c` | 272 | STA 初始化、扫描、连接、NVS 凭据、断线自动重连 |
| `weather_app.c` | 223 | Open-Meteo 拉取与 JSON 轻量解析 |
| `tool_app.c` | 176 | 中文关键词识别：音量、定时、拍照 |
| `text_sanitize.c` | 192 | 将字库不支持的字符转换为 ASCII/中文，去掉 emoji/控制符 |
| `ai_app.c` | 99 | 文本问答队列 + 任务（**`ai_app_ask()` 目前无调用方**） |
| `time_app.c` / `timer_app.c` / `ai_settings.c` / `net_cancel.c` | 92 / 79 / 82 / 76 | 对时、定时、设置、取消 |
| `camera/camera.c` / `led/led.c` | 63 / 25 | 相机 BSP / LED（**LED 未被调用**） |

---

## 3. 运行时：任务、核心与同步

```mermaid
flowchart LR
    subgraph C0["Core 0 — UI / 协议 / 网络"]
        LVGL["LVGL<br/>prio 2 · 6 KB"]
        CT["cam_touch<br/>prio 4 · 3 KB"]
        AI["ai_task<br/>prio 4 · 10 KB"]
        WEA["weather<br/>prio 3 · 8 KB"]
        WAUTO["wifi_auto<br/>prio 3 · 4 KB"]
        WSCAN["wifi_conn / wifi_scan<br/>prio 5 · 4 KB"]
    end

    subgraph C1["Core 1 — 图像采集"]
        CAMT["camera<br/>prio 3 · 4 KB"]
    end

    subgraph FREE["按需创建 · 不绑核"]
        VOICE["voice_ai<br/>vision_ai<br/>ocr_ai<br/>prio 4 · 10 KB"]
        TTS["tts_stream<br/>prio 4 · 10 KB"]
        AUD["audio_rec<br/>audio_test<br/>prio 5 · 4/6 KB"]
        TIMER["timer<br/>prio 4 · 4 KB"]
        FILE["file_parse<br/>prio 4 · 10 KB"]
        HTTPD["httpd<br/>prio 5 · 8 KB"]
    end
```

| 任务 | 创建点 | 核心 / 优先级 / 栈 | 说明 |
| --- | --- | --- | --- |
| `LVGL` | `lcd.c:451` | 未绑 / 2 / 6 KB | `lv_timer_handler()` 主循环 |
| `camera` | `main.c:200` | 1 / 3 / 4 KB | 相机模式与识图预览，直刷 LCD |
| `cam_touch` | `main.c:211` | 0 / 4 / 3 KB | 预览层返回/快门命中检测，20 ms 轮询 |
| `ai_task` | `ai_app.c:77` | 0 / 4 / 10 KB | 等待问答队列（当前无人投递） |
| `weather` | `weather_app.c:215` | 0 / 3 / 8 KB | 每次请求创建一次 |
| `wifi_auto` | `wifi_app.c:178` | 未绑 / 3 / 4 KB | 每 10 s 检查并重连已保存网络 |
| `wifi_conn` / `wifi_scan` | `ui.c:287`、`ui.c:323` | 未绑 / 5 / 4 KB | 连接、扫描期间保持 UI 响应 |
| `voice_ai` / `vision_ai` / `ocr_ai` | `voice_assistant.c:849/763/789` | 未绑 / 4 / 10 KB | 三条业务流水线，各自跑完即删 |
| `tts_stream` | `voice_assistant.c:129` | 未绑 / 4 / 10 KB | 按句消费 TTS 队列，流式播放 |
| `audio_rec` / `audio_test` | `audio_app.c:279`、`audio_app.c:435` | 未绑 / 5 / 4/6 KB | PDM 采集、录音回放测试 |
| `timer` | `timer_app.c:47` | 未绑 / 4 / 4 KB | 任务通知 + 截止时间 |
| `file_parse` | `file_upload.c:369` | 未绑 / 4 / 10 KB | 上传后调用 Files API |
| `httpd` | `file_upload.c:395` | ESP-IDF 默认 / 8 KB | `/`、`/upload`、`/photo.jpg`、`/ota`、`/ota/upload` |
| `ota_verify` | `main.c:216` | 未绑 / 2 / 3 KB | 启动 10 s 后确认新固件有效，取消回滚 |
| `ota_reboot` | `ota_app.c:250` | 未绑 / 3 / 2 KB | 升级完成后延时 1.2 s 重启 |

同步与共享状态：

| 原语 | 位置 | 保护对象 |
| --- | --- | --- |
| `lvgl_mux`（递归互斥量） | `lcd.c:447` | LVGL 对象树、面板访问；所有跨任务 UI 调用都先 `lvgl_lock()` |
| 相机互斥量 | `camera.c:27` | `esp_camera_fb_get()`，预览与拍照互斥 |
| `s_connect_mutex` | `wifi_app.c:155` | `esp_wifi_connect()` 串行化 |
| WiFi 事件组 | `wifi_app.c:154` | GOT_IP / FAIL 等待 |
| 问题队列（深度 1） | `ai_app.c:75` | `ai_task` 输入 |
| TTS 队列（深度 8） | `voice_assistant.c:147` | 句子文本；配套二值信号量表示任务退出 |
| 任务通知 | `timer_app.c:20` | 定时器唤醒 |
| `s_cancel` + `s_generation` | `voice_assistant.c:29` | 取消标志 + 代际号，丢弃过期结果 |
| `net_cancel` 句柄 | `net_cancel.c` | 记录当前 HTTP client，Back 时直接关闭 socket |

> 所有大缓冲（JPEG、PCM、LLM 回答、图片 base64、天气响应）都优先 `heap_caps_malloc(..., MALLOC_CAP_SPIRAM)`，失败再退回内部 RAM。

---

## 4. 关键数据流

### 4.1 语音提问（按住说话）

```mermaid
sequenceDiagram
    autonumber
    actor U as 用户
    participant UI as ui.c
    participant VA as voice_assistant.c
    participant AUD as audio_app.c
    participant ASR as DeepSeek ASR
    participant TOOL as tool_app.c
    participant LLM as DeepSeek Chat
    participant TTS as deepseek_voice.c TTS

    U->>UI: 按住「按住说话」
    UI->>VA: voice_assistant_begin()
    VA->>AUD: audio_app_record_start()（PDM 16 kHz，PSRAM）
    VA-->>UI: 状态 LISTENING

    U->>UI: 松开
    UI->>VA: voice_assistant_end()
    VA->>AUD: audio_app_record_stop()
    VA->>VA: 创建 voice_ai 任务（PCM 所有权转移）

    VA->>ASR: POST /v1/tools/asr（WAV multipart）
    ASR-->>VA: 识别文本

    VA->>TOOL: tool_app_try_handle(text)
    alt 命中本地工具
        TOOL-->>VA: 音量 / 定时器 / 拍照
        opt 拍照意图
            VA->>VA: capture_vision()（见 4.2）
        end
        VA-->>UI: 显示回复
        VA->>TTS: 可选朗读回复
    else 普通问答
        VA->>TTS: tts_queue_start()
        VA->>LLM: POST /chat/completions（stream=true）
        loop 每个 SSE 增量
            LLM-->>VA: delta 文本
            VA->>UI: ui_ai_stream_append()
            VA->>TTS: 遇到句末标点则入队一句
            TTS->>AUD: PCM 24 kHz 流式写 I2S
        end
        VA->>TTS: tts_queue_finish() + cleanup()
    end
    VA-->>UI: 状态 READY
```

要点：

- 录音不足 100 ms（1600 samples）直接报“说话太短”。
- ASR 文本先过 `tool_app`，命中“音量/定时/拍照”就不再请求 LLM，省时省钱。
- 回答用 SSE 流式显示，同时按 `。！？；.!?;\n` 或 300 字切句，边生成边朗读（首字延迟低）。
- `voice_assistant_abort()` 会置 `s_cancel`、代际号 +1、关闭在途 socket、停 I2S、清空 TTS 队列。

### 4.2 拍照识图 / OCR

```mermaid
sequenceDiagram
    autonumber
    actor U as 用户
    participant UI as ui.c
    participant CAM as camera 任务
    participant TCH as cam_touch 任务
    participant VA as voice_assistant.c
    participant DS as DeepSeek

    U->>UI: 点「拍照识图」或「拍照 OCR」
    UI->>UI: app_mode = VISION / OCR，载入 AI 页
    Note over CAM: 预览帧直接刷到面板<br/>并叠加返回键 / 快门键位图

    U->>TCH: 点快门
    TCH->>VA: voice_assistant_vision() / ocr()
    VA->>CAM: camera_lock + 丢弃 3 帧 + 取 1 帧
    VA->>VA: RGB565 旋转 90°，生成 120x90 缩略图
    VA->>VA: frame2jpg(quality=82)，写 /spiffs/last_photo.jpg

    alt 识图
        VA->>DS: POST /chat/completions（image_url base64）
        DS-->>VA: 描述文本
    else OCR
        VA->>DS: POST /v1/tools/ocr
        DS-->>VA: 识别文字
        VA->>DS: POST /chat/completions（整理 OCR 文本）
        DS-->>VA: 整理后的回答
    end

    VA->>UI: 显示回答
    VA->>DS: POST /v1/tools/tts（stream）
    DS-->>VA: PCM 24 kHz
    VA->>VA: audio_app_stream_write() → I2S
```

要点：

- 采集前连拍丢弃 3 帧，等自动曝光稳定；`camera_lock()` 保证与预览任务不抢帧。
- 识图/OCR 复用 `APP_MODE_VISION` / `APP_MODE_OCR` 的预览层，快门由 `cam_touch` 快速轮询捕获，避免相机阻塞漏点。
- 相机逻辑分辨率与 LCD 一致（320x240），预览时零缩放直刷；拍照时才旋转并编码 JPEG。
- OCR 开关在 AI 设置里，默认关闭；未开启时点 OCR 会提示。

### 4.3 天气查询

```mermaid
sequenceDiagram
    participant UI as ui.c
    participant W as weather_app.c
    participant OM as Open-Meteo
    UI->>W: weather_app_request()
    W->>W: 创建 weather 任务（同刻只允许一个）
    W->>OM: GET /v1/forecast（宁波坐标，免 Key）
    OM-->>W: JSON（当前 + 当日）
    W->>W: strstr/strtod 轻量解析 + 天气代码中文化
    W->>UI: ui_weather_show_result() / show_error()
```

不走 LLM，固定宁波坐标，无需 API Key。

### 4.4 文件上传（浏览器 → 设备 → DeepSeek Files）

```mermaid
sequenceDiagram
    participant B as 浏览器
    participant S as file_upload.c httpd :80
    participant FS as SPIFFS
    participant DS as DeepSeek Files
    participant AI as ai_client.c

    B->>S: GET /
    S-->>B: 上传页面 HTML
    B->>S: POST /upload（≤ 3 MB）
    S->>FS: 写入 /spiffs/upload.bin
    S-->>B: 上传完成，设备开始解析
    S->>DS: POST /files（multipart，purpose=text_recognition）
    DS-->>S: file_id
    S->>AI: ai_client_set_file_id(file_id)
    Note over AI: 后续每次提问自动附带 file 内容块<br/>需在 AI 设置中开启“文件输入”

    B->>S: GET /photo.jpg
    S-->>B: 最近一次拍照/OCR 原图
```

### 4.5 本地工具（不经云端）

```mermaid
flowchart LR
    T["ASR 文本"] --> R{"关键词"}
    R -->|"音量 / 大声 / 静音 / 数字"| V["解析 0-100<br/>audio_app_set_volume + NVS"]
    R -->|"定时 / 提醒 / 闹钟"| TM["解析 中文数字+单位<br/>timer_app_start()"]
    R -->|"拍照 / 识图 / 看看这是什么"| P["capture_vision()"]
    V --> UI["ui_ai_show_answer()"]
    TM --> UI
    P --> UI
    TM -.->|"到点"| B["audio_app_beep()"]
    B --> UI2["ui_ai_show_answer(label)<br/>状态 TIMER"]
```

### 4.6 固件升级（浏览器 → A/B 槽 → 重启）

```mermaid
sequenceDiagram
    participant B as 浏览器
    participant S as httpd :80
    participant O as ota_app.c
    participant F as Flash

    B->>S: GET /ota
    S-->>B: 升级页（当前版本 / 运行槽 / 设备 IP）
    B->>S: POST /ota/upload（app.bin，带 Content-Length）
    S->>O: ota_app_begin(len)
    O->>F: esp_ota_get_next_update_partition()
    Note over O,F: 目标永远是非运行槽（ota_0 / ota_1 互为备份）
    loop 每 4 KB，每 64 KB 让出一次 CPU
        S->>O: ota_app_write(buf, n)
        O->>F: esp_ota_write()
        O-->>S: 进度回调 → LVGL 进度条
    end
    S->>O: ota_app_end()
    O->>F: esp_ota_end() 校验镜像
    O->>F: esp_ota_set_boot_partition() 写 otadata
    O->>O: 延时 1.2 s → esp_restart()
    Note over O: 新固件启动后 boot_confirm_task 等 10 s，<br/>正常则 mark valid，异常则下次上电回滚
```

要点：

- **是 A/B 双槽，但不是 Android 的 seamless A/B**：`ota_0` 与 `ota_1` 各 4 MB 对称，`otadata` 记录启动槽。升级只写非运行槽，所以升级过程中旧固件始终完整可运行。
- **必须重启才生效**：没有后台静默下载、没有免重启切换，也没有 boot_control HAL。
- **失败不砖**：上传不完整（`remaining != 0`）时 `ota_app_abort()`，不切换启动分区；镜像校验失败时 `esp_ota_end()` 直接拒绝。
- **可回滚**：`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`，新镜像首次启动处于 `PENDING_VERIFY`，10 秒后由 `ota_app_confirm_boot()` 转 VALID。

---

## 5. UI 页面与模式

`app_mode_t` 同时承担“当前页面”和“相机任务是否工作”的开关（`main.c` 的 `camera_mode_active()` 判断 CAMERA / VISION / OCR）。例外：**系统升级页不占用新的 `app_mode` 值**，进入时保持 `APP_MODE_MENU`，相机任务自然不工作。

```mermaid
stateDiagram-v2
    state "MENU 主菜单" as MENU
    state "AI 对话" as AI
    state "AI 设置" as AI_CFG
    state "摄像头预览" as CAMERA
    state "识图预览" as VISION
    state "OCR 预览" as OCR
    state "WiFi 列表" as WIFI
    state "WiFi 密码" as WIFI_PW
    state "天气" as WEATHER
    state "触摸校准" as CALIB
    state "音频测试" as AUDIO
    state "系统升级" as OTA

    [*] --> MENU
    MENU --> AI: AI 助手
    MENU --> CAMERA: 摄像头
    MENU --> WIFI: WiFi 设置
    MENU --> WEATHER: 宁波天气
    MENU --> CALIB: 触摸校准
    MENU --> AUDIO: 音频测试
    MENU --> OTA: 系统升级

    AI --> AI_CFG: 设置
    AI_CFG --> AI: Back
    AI --> VISION: 拍照识图
    AI --> OCR: 拍照 OCR

    VISION --> AI: 快门 / 返回
    OCR --> AI: 快门 / 返回

    WIFI --> WIFI_PW: 选择 AP
    WIFI_PW --> WIFI: Back
    WIFI --> MENU: Back
    WEATHER --> MENU: Back
    CALIB --> MENU: 校准完成 / Back
    AUDIO --> MENU: Back
    OTA --> MENU: Back
    CAMERA --> MENU: 返回键
```

界面实现要点：

- 页面在 `ui_init()` 里一次性创建，切换用 `lv_scr_load()`；从相机预览返回菜单时需 `lv_obj_invalidate()` 强制整屏重绘（预览是绕过 LVGL 直刷的）。
- 主菜单两张 `lv_timer`：1 s 刷新 WiFi 状态，30 ms 处理卡片点击/滚动判定。
- 摄像头预览的“返回 / 快门”不是 LVGL 控件，而是预渲染 RGB565 位图，由 `cam_touch` 用坐标命中检测。
- 所有 UI 更新都要求持有 `lvgl_mux`；`voice_assistant.c` 里的 `ui_show_*` 封装已自动加锁。

---

## 6. 模块依赖

```mermaid
flowchart LR
    main["main.c"]
    ui["ui.c"]
    va["voice_assistant.c"]
    aiapp["ai_app.c"]
    aic["ai_client.c"]
    dv["deepseek_voice.c"]
    ocr["deepseek_ocr.c"]
    dvis["deepseek_vision.c"]
    tool["tool_app.c"]
    aud["audio_app.c"]
    cam["camera/camera.c"]
    lcd["lcd.c"]
    wifi["wifi_app.c"]
    wea["weather_app.c"]
    timer["timer_app.c"]
    up["file_upload.c"]
    ota["ota_app.c"]
    set["ai_settings.c"]
    tm["time_app.c"]
    san["text_sanitize.c"]
    nc["net_cancel.c"]
    led["led/led.c"]

    main --> ui
    main --> va
    main --> aud
    main --> wifi
    main --> wea
    main --> timer
    main --> set
    main --> tm
    main --> up
    main --> ota
    main --> cam
    main --> lcd
    main --> aiapp
    main -.-> led

    ui --> va
    ui --> aud
    ui --> wifi
    ui --> wea
    ui --> aic
    ui --> set
    ui --> lcd
    ui --> san
    ui -.-> aiapp

    va --> aic
    va --> dv
    va --> ocr
    va --> dvis
    va --> aud
    va --> cam
    va --> tool
    va --> set
    va --> nc
    va --> lcd

    aic --> wifi
    aic --> tm
    aic --> nc
    dv --> aud
    dv --> san
    dv --> nc
    ocr --> nc
    dvis --> nc

    tool --> aud
    tool --> timer
    tool --> lcd
    up --> aic
    up --> set
    up --> lcd
    ota --> up
    wea --> wifi
    wea --> lcd
    timer --> aud
    timer --> lcd
    ui --> lvgl["LVGL 8.3"]
    lcd --> lvgl
    font["font_cjk_16.c"] --> lvgl
```

> 只有 `main`、`ui`、`voice_assistant` 三个“编排者”直接依赖多个业务模块；云客户端之间互不依赖，便于单独替换。
> 虚线表示仅包含头文件、没有实际调用：`ui.c → ai_app.h`、`main.c → led.h`。

---

## 7. 关键设计决策

1. **双核分工**：图像采集固定在 Core 1，UI、网络、协议栈留在 Core 0，避免相机 DMA/取帧拖慢 LVGL。
2. **双总线**：LCD 走 SPI2，触摸走 SPI3（按原理图 TCLK/TCS/TDIN/TDO 独立），避免触摸采样和刷屏互相阻塞。
3. **两种刷屏路径**：普通界面走 LVGL 脏区刷新；相机预览走 `lcd_draw_bitmap_sync()` 直刷整帧，再手动叠加快门/返回位图。
4. **锁的层次**：跨任务 UI 一律 `lvgl_lock()`，相机帧一律 `camera_lock()`；需要同时持有时按“先 camera、后 lvgl”的固定顺序短持有，避免死锁。
5. **流式优先**：LLM 用 SSE，TTS 用 HTTP 流式 PCM，句子级流水，显著降低“开口延迟”。
6. **取消机制**：`s_cancel` + `s_generation` 保证过期任务结果不落到新页面；`net_cancel` 关闭在途 socket，长请求可立即退出。
7. **PSRAM 优先**：图像、音频、JSON 大缓冲全部走 PSRAM；内部 RAM 留给 Wi-Fi/TLS/LVGL。
8. **配置持久化**：全部走 NVS，无 SD 卡依赖；SPIFFS 只放上传文件与最近一张照片。
9. **A/B 双槽升级**：`ota_0` / `ota_1` 各 4 MB 对称，升级只写非运行槽；写坏也不会变砖——上传不完整直接 abort，镜像校验不过 `esp_ota_end()` 拒绝，新固件 10 秒内崩溃则下次上电自动回滚。
10. **复用而非新增服务**：OTA 页面挂在 `file_upload.c` 已有的 `httpd :80` 上，不额外起服务器、不额外占端口。

NVS 命名空间：

| 命名空间 | 键 | 内容 |
| --- | --- | --- |
| `wifi_cfg` | SSID / PASSWORD | WiFi 凭据，供开机自动重连 |
| `ai_cfg` | `web` / `ocr` / `file` | 联网搜索（默认开）、OCR（默认关）、文件输入（默认关） |
| `audio_cfg` | `vol` | 软件音量 0–100（默认 60） |
| `touch_cal` | `xl` / `xr` / `yt` / `yb` | 四角触摸校准原始值 |

启动顺序（`app_main`）：

```text
NVS init
  → bsp_camera_init()          相机 + 互斥量
  → lcd_init()                 面板 / 触摸 / LVGL / LVGL 任务
  → wifi_app_init()            STA + 自动重连任务
  → ai_settings_init()
  → time_app_init()            SNTP
  → timer_app_init()
  → ota_app_init()             打印运行槽 / 备用槽
  → file_upload_init()         SPIFFS + httpd :80（挂载 /ota 路由）
  → camera 任务（Core 1）
  → ui_init()                  建全部页面，载入主菜单
  → ai_app_init()
  → weather_app_init()
  → audio_app_init()           PDM + I2S
  → voice_assistant_init()
  → cam_touch 任务（Core 0）
  → ota_verify 任务            10 s 后确认固件有效
```

---

## 8. 现状备注（与图相关）

- `ai_app.c` 的 `ai_task` 与队列仍然创建，但 `ai_app_ask()` 没有任何调用方，文本问答实际全部走 `voice_assistant` 的流式链路。
- `led/led.c` 未被 `main.c` 调用，GPIO43 目前未使用。
- `wifi_app_forget_credentials()`、`timer_app_cancel()`、`timer_app_is_active()` 已实现但暂无 UI/业务调用。
- 触摸并发：LVGL 的 `read_cb` 仅在 `APP_MODE_CAMERA` 下让位；在 `VISION` / `OCR` 预览时，`cam_touch` 与 LVGL 输入设备会同时读取同一个 XPT2046 句柄，存在重复读/竞争的可能（目前靠 SPI 事务与短轮询掩盖）。若要彻底解决，可让 `read_cb` 在三种相机模式下都返回 RELEASED，或给触摸读取加互斥量。
- `ai_config.h` 中的 API Key 为明文编译进固件，公开仓库前需移除并改为 NVS/配网写入。
- OTA 已实机验证（2026-11-24）：浏览器 POST 2.25 MB 约 22 s，写 `ota_1` 成功、重启切槽、`otadata` 两槽均为 VALID。**注意**：`idf.py flash` 会同时烧 `ota_data_initial.bin` 清空 otadata，所以串口烧录后设备回到 `ota_0` 启动；只用 esptool 单烧 app 不烧 otadata 时，设备会继续从另一个槽启动。
