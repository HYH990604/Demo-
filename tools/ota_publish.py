#!/usr/bin/env python3
"""把编译好的固件打包成云端 OTA 发布物。

用法：
    python tools/ota_publish.py --version 1.1.0
    python tools/ota_publish.py --version 1.1.0 --notes "修复 WiFi 重连"
    python tools/ota_publish.py --version 1.1.0 --url-base https://cdn.example.com/esp32-cam/
    python tools/ota_publish.py --version 1.1.0 --serve 8000

产物（默认在 dist/ 下）：
    esp32_cam_video-1.1.0.bin   带版本号的固件
    manifest.json               设备拉取的版本清单

把这两个文件上传到任意静态托管（OSS / COS / GitHub / nginx），
# 再把 manifest.json 的地址填到设备 /ota 页面即可。
"""

import argparse
import datetime
import hashlib
import http.server
import json
import os
import shutil
import socketserver
import sys

DEFAULT_BIN = os.path.join("build", "esp32_cam_video.bin")
APP_NAME = "esp32_cam_video"


def sha256_of(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


def main() -> int:
    ap = argparse.ArgumentParser(description="生成云端 OTA 的 manifest.json")
    ap.add_argument("--bin", default=DEFAULT_BIN, help="编译产物，默认 build/esp32_cam_video.bin")
    ap.add_argument("--version", required=True, help="语义化版本号，如 1.1.0（必须大于设备当前版本）")
    ap.add_argument("--out", default="dist", help="输出目录，默认 dist")
    ap.add_argument("--url-base", default="",
                    help="固件所在目录的公开地址，如 https://cdn.example.com/esp32-cam/；"
                         "留空则 manifest 里写相对路径")
    ap.add_argument("--notes", default="", help="版本说明，设备暂不显示，留给云端/网页用")
    ap.add_argument("--force", action="store_true",
                    help="即使版本号相同/更低也强制升级（灰度回滚时有用）")
    ap.add_argument("--serve", type=int, metavar="PORT",
                    help="生成后顺便在 0.0.0.0:PORT 起一个测试用 HTTP 服务")
    args = ap.parse_args()

    if not os.path.isfile(args.bin):
        print(f"找不到固件：{args.bin}\n先执行 idf.py build", file=sys.stderr)
        return 1

    os.makedirs(args.out, exist_ok=True)
    fw_name = f"{APP_NAME}-{args.version}.bin"
    fw_path = os.path.join(args.out, fw_name)
    shutil.copyfile(args.bin, fw_path)

    size = os.path.getsize(fw_path)
    digest = sha256_of(fw_path)

    if args.url_base:
        base = args.url_base if args.url_base.endswith("/") else args.url_base + "/"
        fw_url = base + fw_name
    else:
        # 相对 manifest 所在目录，换个 CDN 域名不用重打包。
        fw_url = fw_name

    manifest = {
        "version": args.version,
        "url": fw_url,
        "size": size,
        "sha256": digest,
        "notes": args.notes,
        "force": bool(args.force),
        "released_at": datetime.datetime.now().astimezone().isoformat(timespec="seconds"),
    }

    manifest_path = os.path.join(args.out, "manifest.json")
    with open(manifest_path, "w", encoding="utf-8") as f:
        json.dump(manifest, f, ensure_ascii=False, indent=2)
        f.write("\n")

    print(f"固件   : {fw_path}  ({size} 字节, {size / 1048576:.2f} MB)")
    print(f"SHA-256: {digest}")
    print(f"清单   : {manifest_path}")
    print(f"版本   : {args.version}  force={manifest['force']}")
    print()
    print("下一步：把这两个文件上传到静态托管，然后")
    print(f"  设备上填 manifest 地址：<你的域名>/{'/'.join(os.path.relpath(manifest_path, args.out).split(os.sep))}")

    if args.serve:
        handler = lambda *a, **kw: http.server.SimpleHTTPRequestHandler(
            *a, directory=os.path.abspath(args.out), **kw)
        with socketserver.TCPServer(("0.0.0.0", args.serve), handler) as httpd:
            host = os.environ.get("OTA_SERVE_HOST", "<本机局域网 IP>")
            print()
            print(f"测试服务已启动：http://{host}:{args.serve}/manifest.json")
            print("（仅用于同网段验证；公网请用 HTTPS 静态托管）Ctrl+C 结束")
            try:
                httpd.serve_forever()
            except KeyboardInterrupt:
                print("\n已停止")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
