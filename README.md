# esp32_cam_video

ESP32-S3 摄像头 / 语音助手项目，带 A/B 双槽 OTA（局域网上传 + 云端 COS 分发）。

## 恢复说明

本文件在工作区文件丢失后重建。原始 README 内容未能从备份中恢复；
项目源码、配置、文档与发布物已从 WorkBuddy 文件历史、会话记录、编译快照及云端恢复。

## 关键入口

- `main/main.c`：程序入口、OTA 启动确认任务
- `main/ui.c`：LVGL 界面（含「系统升级」页）
- `main/ota_app.c/.h`：局域网 HTTP 上传升级、`/ota` 页面
- `main/ota_cloud.c/.h`、`main/ota_config.h`：云端 manifest 检查 + 流式下载升级
- `partitions.csv`：16 MB Flash 双 OTA 分区
- `docs/OTA_CLOUD.md`、`docs/COS_SETUP.md`：云端 OTA 部署说明
- `tools/ota_publish.py`：生成带版本号的 bin 与 manifest.json

## 发版

```bash
# 修改 sdkconfig 中 CONFIG_APP_PROJECT_VER
idf.py build
python tools/ota_publish.py --version x.y.z --notes "更新说明"
```

把 `dist/` 下两个文件上传到对象存储，manifest 设为公有读并配置 `Cache-Control: no-cache`。
