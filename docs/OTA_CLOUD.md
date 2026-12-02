# 云端 OTA（脱离局域网）

## 1. 为什么要改

原来的升级方式：设备起一个 HTTP 服务（`:80/ota`），手机连同一个 WiFi，浏览器打开
`http://192.168.1.7/ota` 上传 bin。**设备必须和手机在同一网段**，出门在外就没法升级。

现在的做法搬到云端，链路和汽车 ECU 的 OTA 是同一套思路：

```
开发者                                    设备
  │ 编译                                     │
  │ ota_publish.py 打包 manifest              │
  ▼                                          │
静态托管（OSS / COS / GitHub / nginx）        │
  │                                          │
  │  GET manifest.json  ◄────────────────────┤ 1. 检查版本
  │  GET xxx.bin        ◄────────────────────┤ 2. 流式下载
  │                                          │ 3. SHA-256 校验
  │                                          │ 4. 写空闲槽 → 切启动分区 → 重启
  │                                          │ 5. 10 秒后确认有效，否则回滚
```

设备只认**一个 URL**——指向 `manifest.json` 的地址。固件放哪里、用什么 CDN，
设备都不关心；换服务器只要改这个地址，不用重新烧固件。

## 2. manifest.json 格式

```json
{
  "version": "1.1.0",
  "url": "esp32_cam_video-1.1.0.bin",
  "size": 2273000,
  "sha256": "9f2c...（64 位小写十六进制）",
  "notes": "新增云端升级",
  "force": false
}
```

| 字段 | 必需 | 说明 |
|---|---|---|
| `version` | 是 | 语义化版本，按 `x.y.z` 数字逐段比较，`1.10.0 > 1.9.0` |
| `url` | 是 | 固件地址。可写绝对地址，也可写相对路径（相对 manifest 所在目录） |
| `size` | 否 | 固件字节数。服务器返回 `Content-Length` 时以实际值为准 |
| `sha256` | 强烈建议 | 下载完成后校验；不填会跳过完整性校验（只打警告） |
| `notes` | 否 | 版本说明，设备暂不显示 |
| `force` | 否 | `true` 时即使版本相同/更低也升级，用于灰度回滚或强制修复 |

## 3. 发布一次升级

```bash
idf.py build

# 1.1.0，固件托管在自有 CDN
python tools/ota_publish.py --version 1.1.0 \
    --url-base https://cdn.example.com/esp32-cam/ \
    --notes "修复 WiFi 重连"

# 产物：dist/esp32_cam_video-1.1.0.bin + dist/manifest.json
```

上传到静态托管后，把 manifest 地址填进设备即可。用 `--url-base` 时，manifest 里写的是
绝对地址；不填则写相对路径，整个目录搬到哪个域名都不用改 manifest。

## 4. 设备端怎么拿到地址

三种方式，优先级从低到高：

1. **编译期默认值**：`main/ota_config.h` 里的 `OTA_MANIFEST_URL_DEFAULT`
2. **NVS 保存值**：浏览器打开 `http://<设备IP>/ota`，在「云端升级地址」里填一次，掉电保存
3. 以后要做批量部署，可以在服务端下发配置，再调 `ota_cloud_set_url()`

地址必须用 `https://`。用 `http://` 只能在局域网测试，公网明文等于把固件交给中间人。
默认值是 `https://ota.example.com/...`，设备会识别为「未配置」并拒绝发起请求。

## 5. 设备上的网页 / 脚本接口

设备仍在 `:80` 起 httpd，除了页面还提供三个接口，方便不开屏幕也能操作：

| 接口 | 方法 | 说明 |
|---|---|---|
| `/ota` | GET | 升级页：版本、运行分区、云端地址、局域网直传入口 |
| `/ota/url` | POST | 设置 manifest 地址，body 为纯文本；空 body 表示恢复默认 |
| `/ota/check` | POST | 触发一次「检查 + 升级」，立即返回，进度看屏幕或串口 |
| `/ota/upload` | POST | 局域网直传固件，保留作为「设备没连外网」时的兜底 |

```bash
curl -X POST --data "https://cdn.example.com/esp32-cam/manifest.json" \
     http://192.168.1.7/ota/url
curl -X POST http://192.168.1.7/ota/check
```

注：`/ota/check` 只是触发，不会同步等到升级完成；设备重启后 HTTP 连接会断，属正常。

## 6. 设备端行为

| 阶段 | 屏幕显示 |
|---|---|
| 检查 | 正在检查云端版本 |
| 无更新 | 已是最新版本 v1.0.0（绿色） |
| 有更新 | 发现 v1.1.0，开始下载 → 写入 flash N% |
| 校验 | 固件校验通过，正在切换启动分区 |
| 完成 | 已升级到 v1.1.0，即将重启（1.2 秒后 `esp_restart()`） |
| 出错 | 具体原因（连不上、HTTP 状态、长度不符、SHA-256 不匹配、镜像无效） |

失败路径都会调 `ota_app_abort()`，**空闲槽被丢弃、启动分区不变**，设备继续跑旧固件。

日志关键词：

```
ota_cloud: cloud 1.1.0 vs local 1.0.0 -> 1
ota_cloud: upgrade started: 2273000 bytes -> ota_1
ota_cloud: sha256 ok: 9f2c...
ota:       upgrade ok: 2273000 bytes, next boot from ota_1
```

## 7. 部署选项

### 阿里云 OSS

```bash
ossutil cp -r dist/ oss://my-bucket/esp32-cam/ --update
# 地址：https://my-bucket.oss-cn-hangzhou.aliyuncs.com/esp32-cam/manifest.json
```

Bucket 设为公共读，开启 HTTPS。`manifest.json` 的缓存时间设短（60 秒或 `no-cache`），
bin 可以设长（内容不变，文件名带版本号）。

### 腾讯云 COS

```bash
coscli cp dist/ cos://my-bucket-1250000000/esp32-cam/ -r
# 地址：https://my-bucket-1250000000.cos.ap-guangzhou.myqcloud.com/esp32-cam/manifest.json
```

### GitHub（免费，国内访问不稳）

把 `dist/` 提交到仓库，用 `https://raw.githubusercontent.com/<user>/<repo>/main/dist/manifest.json`。
raw 域名国内经常超时，只建议做测试；正式发版还是用国内 OSS/COS。

### 自建 nginx

```nginx
server {
    listen 443 ssl;
    server_name ota.example.com;
    root /srv/ota;

    location = /esp32-cam/manifest.json {
        add_header Cache-Control "no-store";
        types { } default_type application/json;
    }
    location /esp32-cam/ {
        types { } default_type application/octet-stream;
        add_header Cache-Control "public, max-age=31536000, immutable";
    }
}
```

## 8. 和「汽车 ECU OTA」的对应关系

| ECU OTA 环节 | 这里的实现 | 备注 |
|---|---|---|
| TSP 平台下发升级任务 | manifest.json | 静态文件即可，不需要后台服务 |
| 车端轮询/接收指令 | 手动点「检查更新」 | 想做成自动，可在 `main.c` 加一个延时任务调 `ota_cloud_check_async()` |
| 下载到本地 | `esp_http_client_read` 流式直写 flash | 不落文件系统，省 PSRAM |
| 完整性校验 | SHA-256 | 已实现 |
| 签名校验 | 未实现 | 见下一节 |
| A/B 分区刷写 | ota_0 / ota_1 + otadata | 已实现 |
| 失败回滚 | 10 秒确认 + 启动失败回退 | 已实现 |
| 升级结果上报 | 未实现 | 需要设备身份 + 上报接口，见下一节 |

## 9. 还能往上做的三件事

**① 签名校验（防篡改）**

HTTPS 防的是传输过程，防不了「CDN 或存储账号被拿到，换掉 manifest 和 bin」。
ECU 级做法是用私钥签 manifest，设备内置公钥验签：

- 发布时对 manifest 的 `version|url|sha256` 做 ECDSA-P256 签名，写进 `signature` 字段
- 设备端用 mbedtls 验签，失败直接拒绝
- 公钥编译进固件，私钥只在 CI 里

工作量不大（mbedtls 的 `mbedtls_pk_verify` 就能做），但现在没有密钥管理需求，先留作扩展点。

**② 灰度 / 分批**

三种做法，从简到繁：

1. 准备多个 manifest 地址（`gray.json` / `stable.json`），不同设备填不同地址
2. manifest 里加 `min_version` / `max_version`，设备自己判断是否在灰度区间
3. 服务端按设备 ID 返回不同 manifest（需要设备身份，见下一条）

`force` 字段已经支持「强制刷回旧版本」。

**③ 设备身份与结果上报**

要做到真正的车队管理，需要：设备唯一 ID（MAC / eFuse）、注册接口、升级结果上报
（成功/失败原因/耗时）。这就要有后台服务了，属于另一个量级的工程；当前静态文件方案
已经能覆盖「不在同一网段也能升级」这个核心诉求。

## 10. 注意事项

- **分区大小**：OTA 槽 4 MB，固件约 2.2 MB，还有余量；加功能后注意 `idf.py size`。
- **断电**：写入中途断电，空闲槽内容不完整，但启动分区没变，设备照常启动旧固件，重新升级即可。
- **CDN 缓存**：manifest 一定不能长缓存，否则设备永远看不到新版本。bin 带版本号可以放心缓存。
- **系统时间**：TLS 校验证书有效期，设备时间停在 1970 时会握手失败。代码里会等 SNTP 最多 15 秒；
  如果路由器屏蔽 NTP，HTTPS 升级会一直失败——这是最容易踩的坑。
- **串口烧录会回到 ota_0**：`idf.py flash` 会写 `ota_data_initial.bin` 清空 otadata，属正常现象。
- **只传 app bin**：`build/esp32_cam_video.bin`，不要传 bootloader 或合并镜像，否则 `esp_ota_end` 会拒绝。
