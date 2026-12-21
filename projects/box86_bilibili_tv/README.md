# BOX86 Bilibili TV（`box86_bilibili_tv`）

BOX86 Bilibili TV 是面向 **BK7258 BOX86**（16 MiB PSRAM、480×480 RGB 触控屏）的 Bilibili 播放器固件，支持在线浏览与搜索播放（配合局域网转码服务）以及 FAT32 TF 卡本地视频播放。

## 文档导航

* **普通用户**：请阅读 [USAGE.md](USAGE.md)（刷入固件、TF 卡字体与本地视频、Wi-Fi 与转码服务配置、USB 共享存储与缓存管理）。
* **开发者 / AI Agent**：请阅读 [DEVELOPMENT.md](DEVELOPMENT.md)（环境依赖、构建烧录、目录与工具脚本、串口调试与验证清单）。

## 核心特性

* **在线浏览与搜索**：连接 Wi-Fi 后可在 480×480 触控屏上浏览推荐与热门视频，内置支持拼音输入的搜索键盘。
* **播放控制与弹幕**：播放时支持暂停、拖拽进度条、快进/快退 10 秒、点击调节亮度与音量，以及弹幕开关、密度与不透明度调节。
* **本地视频与关联播放**：支持从 FAT32 TF 卡播放兼容的 MP4 / MOV 文件；文件名包含对应 B 站视频 ID 时，点击该视频卡片会直接播放本地文件。
* **局域网转码播放**：搭配 [tools/mjpeg_server.py](tools/mjpeg_server.py) 在 PC 端运行 FFmpeg 转码，并在 TF 卡上分段缓存音视频以便回放与拖拽。
* **USB 共享存储**：通过 USB1 将 TF 卡挂载为电脑磁盘，方便管理视频与缓存。

## 开源致谢

* 基于 `box86_template` 与 Beken Armino SMP（`sdk/bk_avdk_smp`），UI 使用 LVGL v9。
* Bilibili API 签名与部分解析来自 `YuzukiHD/zephyr-components`（见 [ap/bilibili/api/README.md](ap/bilibili/api/README.md)）。
* 软件 H.264 解码使用 `h264bsd`（见 [ap/bilibili/platform/media/decoder/README.md](ap/bilibili/platform/media/decoder/README.md)）。
