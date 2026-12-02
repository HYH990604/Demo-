#ifndef __OTA_CLOUD_H__
#define __OTA_CLOUD_H__

#include <stdbool.h>
#include "esp_err.h"

/*
 * 云端（网络）OTA：从 manifest.json 读取最新版本，比较版本号后把固件流式
 * 写进空闲的 OTA 槽，校验 SHA-256，切换启动分区并重启。
 *
 * manifest.json 格式：
 *   {
 *     "version": "1.1.0",
 *     "url": "https://cdn.example.com/esp32-cam/esp32_cam_video-1.1.0.bin",
 *     "size": 2260000,
 *     "sha256": "3f2a...",
 *     "notes": "新增云端升级",
 *     "force": false
 *   }
 *
 * url 可以写相对路径（如 "esp32_cam_video-1.1.0.bin"），会相对 manifest
 * 所在目录解析。
 */

typedef enum {
    OTA_CLOUD_IDLE = 0,
    OTA_CLOUD_CHECKING,     /* 正在拉 manifest */
    OTA_CLOUD_UP_TO_DATE,   /* 已是最新版本 */
    OTA_CLOUD_DOWNLOADING,  /* 下载并写入 flash */
    OTA_CLOUD_VERIFYING,    /* 校验 SHA-256 / 切换启动分区 */
    OTA_CLOUD_DONE,         /* 升级完成，即将重启 */
    OTA_CLOUD_ERROR,
} ota_cloud_state_t;

/* msg 为可直接显示的简短中文，percent < 0 表示该阶段没有进度。 */
typedef void (*ota_cloud_status_cb_t)(ota_cloud_state_t state, const char *msg, int percent);

/* 读取 NVS 中保存的 manifest 地址（没有则用 OTA_MANIFEST_URL_DEFAULT）。 */
void ota_cloud_init(void);

/* 当前生效的 manifest 地址；返回空串表示未配置。 */
const char *ota_cloud_url(void);

/* 保存 manifest 地址到 NVS（传空串则恢复默认值）。 */
esp_err_t ota_cloud_set_url(const char *url);

/* 地址是否是可用配置（非空且不是 example.com 占位符）。 */
bool ota_cloud_url_configured(void);

/* 状态回调，UI 注册一次即可。 */
void ota_cloud_set_status_cb(ota_cloud_status_cb_t cb);

/* 起后台任务做“检查 + 升级”。返回 ESP_ERR_INVALID_STATE 表示已有任务在跑。 */
esp_err_t ota_cloud_check_async(void);

/* 单次同步执行，供任务内部调用。
 * *upgraded 返回 true 表示真的写入并切换了启动分区（此时调用者负责重启）；
 * 返回 false 表示只是检查了一下（已是最新 / 出错），不需要重启。 */
esp_err_t ota_cloud_run_once(bool *upgraded);

bool ota_cloud_busy(void);

#endif
