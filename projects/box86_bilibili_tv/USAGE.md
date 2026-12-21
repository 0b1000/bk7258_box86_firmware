# BOX86 Bilibili TV 使用指南

本指南面向最终用户，说明如何刷入固件、准备 TF 卡字体与本地视频、连接 Wi-Fi 与局域网转码服务，以及通过 USB 管理 TF 卡。

## 1. 准备与刷入固件

需要准备：BK7258 BOX86（16 MiB PSRAM、480×480 屏与 CHSC5xxx 触控）、FAT32 TF 卡、数据线/串口工具。

使用完整合包文件：`build/bk7258/box86_bilibili_tv/package/all-app.bin`。

* **命令行烧录**：
  ```sh
  bk_loader download -r -i all-app.bin -p /dev/ttyUSB0
  ```
* **图形工具烧录**：在 [BKFIL](https://dl.bekencorp.com/tools/bkfil/v4) 中选择串口与 `all-app.bin` 即可。

## 2. 首次启动与 TF 卡目录

1. 确认 TF 卡为 **FAT32** 格式。
2. 将中文字体 [bili-cjk-14.bin](fonts/bili-cjk-14.bin) 复制到 TF 卡的 `bilibili/fonts/` 目录，用于显示完整中文界面（详见 [fonts/README.md](fonts/README.md)）。
3. 将本地视频放在 TF 卡根目录，插卡开机；未保存 Wi-Fi 时默认进入「本地」标签页，点击文件名播放，顶部下拉可刷新新拷入的视频。
4. 点击右上角齿轮 → 「无线网络」扫描或手动添加 Wi-Fi；连接后配置会自动保存到 TF 卡，下次开机自动重连。

| TF 卡路径 | 用途 |
| --- | --- |
| 卡根目录 | 本地 MP4 / MOV 视频文件 |
| `bilibili/fonts/` | 中文字体 `bili-cjk-14.bin` |
| `bilibili/configs/settings.cfg` | 已保存的 Wi-Fi、转码服务、密码与播放设置 |
| `bilibili/covers/` | 封面图缓存 |
| `bilibili/danmakus/` | 弹幕缓存 |
| `bilibili/videos/` | 转码音视频分段缓存 |

## 3. 播放控制与本地视频转码

* **触控操作**：播放时支持暂停、拖动进度条、前后跳转 10 秒；点击画面可调亮度与音量，也可控制弹幕开关、密度与不透明度。
* **本地格式要求**：
  * **H.264 MP4**：逐行扫描 Baseline Profile，最多 3 个参考帧，音频 AAC-LC。
  * **MJPEG MOV**：硬件解码，要求 Baseline JPEG、4:2:2 采样且宽度为 32 的倍数。
* **FFmpeg 转换示例**：
  ```sh
  ffmpeg -i input.mp4 \
    -vf "scale=640:480:force_original_aspect_ratio=decrease:force_divisible_by=2" \
    -r 24 -c:v libx264 -profile:v baseline -pix_fmt yuv420p -refs 2 \
    -maxrate 1500k -bufsize 300k -c:a aac -profile:a aac_low \
    -movflags +faststart box86.mp4
  ```

## 4. 使用 PC 转码服务观看在线视频

确保电脑与 BOX86 在同一局域网，且电脑已安装 `ffmpeg`（位于 `PATH`）与 Python 依赖 `Pillow`：

1. 启动转码服务（默认监听所有 IPv4 网卡，TCP `8765` / UDP `8766`）：
   ```sh
   python tools/mjpeg_server.py
   ```
   服务启动后会打印密码文件路径；也可通过 `--token` 指定密码、通过 `--bind` 指定监听地址。
2. 打开密码文件查看密码，在 BOX86「设置 → 转码服务」点击附近服务旁的刷新图标，选择电脑并输入密码（或手动填写 `http://<电脑IP>:8765/bilibili`）。
3. 从推荐、热门或搜索结果打开视频即可播放；插入 TF 卡时会自动分段缓存。

## 5. USB 共享存储与缓存管理

* **共享 TF 卡**：用数据线连接 BOX86 **USB1** 口到电脑，在「设置 → 存储」打开「共享存储」。共享期间电脑独占访问 TF 卡；关闭开关前请先在电脑端安全弹出磁盘。回到「本地」页下拉即可重新扫描文件。
* **缓存管理**：在「设置 → 存储 → 缓存管理」可查看或清理封面/弹幕/视频分段缓存，默认总上限 `128 MiB`，可按需调整。
