#ifndef __OTA_CONFIG_H__
#define __OTA_CONFIG_H__

/*
 * 云端升级配置。
 *
 * 设备只认一个 URL：指向 manifest.json 的地址。固件本体放在哪里、用什么
 * 服务分发（阿里云 OSS / 腾讯云 COS / GitHub / nginx ...）都无所谓，只要
 * 这个 URL 能通过 HTTPS 访问到 manifest 即可。
 *
 * 三种设置方式，优先级从低到高：
 *   1. 本文件里的默认值（编译进固件）
 *   2. NVS 里保存的值（设备网页 /ota 上填一次即可，掉电保存）
 *   3. 以后如需批量部署，可以再加上从云端下发配置
 *
 * 注意：必须用 https://，设备会校验证书（esp_crt_bundle）。用 http:// 只能
 * 在局域网内测试，公网明文传输等于把固件交给中间人。
 */
#define OTA_MANIFEST_URL_DEFAULT "https://ota.example.com/esp32-cam/manifest.json"

/* NVS 命名空间与键名，改这里会丢掉已保存的地址。 */
#define OTA_CFG_NVS_NAMESPACE "ota_cfg"
#define OTA_CFG_NVS_KEY_URL   "url"

/* manifest / 固件下载的超时与分块大小。 */
#define OTA_MANIFEST_MAX_LEN  4096
#define OTA_DOWNLOAD_CHUNK    4096

#endif
