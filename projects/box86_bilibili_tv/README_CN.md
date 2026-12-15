# BOX86 哔哩哔哩电视

[English](README.md)

这是 BK7258 BOX86 的 B 站播放器固件。连上 Wi-Fi 后，可以在 480×480 触摸屏上浏览推荐和热门，用拼音键盘搜索。也可以播放 TF 卡里格式兼容的 MP4 或 MOV。文件名含有 BV 号时，点对应的 B 站视频卡片会优先播放本地文件。

播放时可以暂停、拖动进度条或前后跳 10 秒。点画面可以调亮度和音量。弹幕可以关闭，密度和透明度可以单独调节。

## 需要什么

- BK7258 BOX86，配有 16 MiB PSRAM、480×480 屏幕和 CHSC5xxx 触摸。
- FAT32 格式的 TF 卡，用来存放字库、影片、设置和缓存。
- 一台 Linux 电脑，以及能连接 BOX86 的 UART0 的数据线或串口适配器。

## 编译和烧录

### 下载代码

以下步骤以 Ubuntu 22.04 为例。先安装 Git，再克隆仓库和 SDK 子模块。

```sh
sudo apt install git
git clone --recurse-submodules https://github.com/0b1000/box86_firmware.git
cd box86_firmware
```

如果已经下载过代码，在仓库根目录运行 `git submodule update --init --recursive` 取得项目指定的 SDK。

### 安装构建依赖

安装 Make、CMake、Ninja、Python 和 ARM 交叉编译工具。

```sh
sudo apt install make cmake ninja-build python3 \
  gcc-arm-none-eabi binutils-arm-none-eabi libnewlib-arm-none-eabi \
  libstdc++-arm-none-eabi-newlib
```

SDK 从 `/opt/gcc-arm-none-eabi-10.3-2021.10/bin` 读取工具链，系统包把 `arm-none-eabi-*` 装在 `/usr/bin`。如果 SDK 要求的路径还不存在，把工具链目录软链接到 `/usr`。

```sh
sudo ln -sT /usr /opt/gcc-arm-none-eabi-10.3-2021.10
```

在仓库根目录用 `uv` 创建并激活 `.venv`，一次装齐 SDK 打包、串口监听和电脑转码的 Python 依赖。后续命令在这个环境里运行。换终端时，在仓库根目录重新执行 `. .venv/bin/activate`。[安装 uv](https://docs.astral.sh/uv/getting-started/installation/)

```sh
uv venv .venv
. .venv/bin/activate
uv pip install pycryptodome click future click-option-group \
  'cryptography>=40' Jinja2 PyYAML cbor2 intelhex pyserial Pillow
```

### 编译固件

在仓库根目录运行以下命令。编译完成后，固件在工程目录的 `build/bk7258/box86_bilibili_tv/package/all-app.bin`。

```sh
cd projects/box86_bilibili_tv
make bk7258
```

### 烧录和查看日志

把 BOX86 的 UART0 接到电脑。在 BKFIL 里选择串口和刚生成的 `all-app.bin`，烧录后以 115200 波特率打开串口看启动日志。[下载 BKFIL](https://dl.bekencorp.com/tools/bkfil/v4)

安装 `bk_loader` 后，在已激活 `.venv` 的终端里进入工程目录，用 Make 一次完成编译、烧录和串口监听。把 `/dev/ttyUSB0` 换成 BOX86 的串口。

```sh
make bk7258 run tty PORT=/dev/ttyUSB0
```

只看日志时，运行 `make tty PORT=/dev/ttyUSB0`。按 `Ctrl+]` 退出。[串口监视器](../../tools/bk_monitor.py)

## 第一次开机

1. 在电脑上确认 **TF 卡的文件系统是 FAT32**。需要重新格式化时，先备份卡里的文件，再选择 FAT32。
2. 把 `bili-cjk-14.bin` 复制到 TF 卡的 `bilibili/fonts/` 目录。BOX86 开机时会读取这个字库来显示完整的中文界面。[下载字库](fonts/bili-cjk-14.bin) · [字库说明](fonts/README.md)
3. 把影片放在 TF 卡根目录，插卡后开机。没有保存过 Wi-Fi 时，BOX86 会进入「本地」。点文件名开始播放。以后加了新影片，在列表顶部下拉就能重扫。
4. 点首页右上角的齿轮，打开「设置」里的「无线网络」。扫描附近的 Wi-Fi 或手动添加。连接成功后，BOX86 把配置存到 TF 卡，下次开机会自动连接。

「无线网络」和「转码服务」页面都可以选择已保存的连接。

### 转换本地影片

如果 MP4 播不了，可以用 FFmpeg 生成一份兼容的副本。下面的命令保留宽高比，把画面转成 640×480 以内的 H.264 Baseline，音轨转成 AAC-LC。

```sh
ffmpeg -i input.mp4 \
  -vf "scale=640:480:force_original_aspect_ratio=decrease:force_divisible_by=2" \
  -r 24 -c:v libx264 -profile:v baseline -pix_fmt yuv420p -refs 2 \
  -maxrate 1500k -bufsize 300k -c:a aac -profile:a aac_low \
  -movflags +faststart box86.mp4
```

本地 H.264 需要逐行编码，最多三个参考帧。对于 MOV，BOX86 也能硬解 MJPEG，要求 Baseline JPEG、4:2:2 采样，宽度为 32 的倍数。H.264 High Profile 可以先转换，也可以用下文的电脑转码服务。

## 用电脑转码在线视频

电脑运行 FFmpeg，BOX86 播放转码后的画面和声音。两台设备需要在同一局域网。

1. 安装 FFmpeg，把 `ffmpeg` 加入 `PATH`。在构建电脑上直接用前面已激活的 `.venv`。如果用另一台电脑，在那台电脑的仓库根目录运行 `uv venv .venv`，激活后运行 `uv pip install Pillow`。Windows PowerShell 用 `.\.venv\Scripts\Activate.ps1` 激活。
2. 在工程目录运行下面的命令。把 `--bind` 后的地址换成电脑的局域网 IPv4 地址，把 `--panel` 后的地址换成 BOX86 的。路由器的设备列表里可以查到 BOX86 的地址。

   ```sh
   python tools/mjpeg_server.py --bind 192.168.1.20 --panel 192.168.1.30
   ```

3. 终端会显示密码文件的位置。读出密码，在 BOX86 的「设置」里打开「转码服务」。点「附近服务」旁的刷新图标，选择电脑并输入密码。也可以在「添加服务」里手动填写 `http://192.168.1.20:8765/bilibili`，其中的 IP 地址要换成电脑的地址。
4. 回到推荐、热门或搜索结果，点一个视频。插有 TF 卡时，BOX86 会把转码音画分段存到卡上。重播或拖动进度时优先读已有片段。

扫不到服务时，先核对两个 IP 地址。电脑防火墙需要放行 TCP 8765 供播放，UDP 8766 供扫描。服务首次运行会生成密码，也可以用 `--token` 自行指定。[转码服务脚本](tools/mjpeg_server.py)

## 从电脑读写 TF 卡

把 BOX86 的 USB1 接到电脑，在「设置」的「存储」栏打开「共享存储」。共享期间由电脑独占 TF 卡。复制完文件后，先在电脑上弹出磁盘，再关闭共享。回到「本地」下拉重扫影片。

| TF 卡路径 | 内容 |
| --- | --- |
| 根目录 | MP4 和 MOV |
| `bilibili/fonts/` | 中文字库 |
| `bilibili/configs/settings.cfg` | 连接记录、密码和播放设置 |
| `bilibili/covers/` | 封面 |
| `bilibili/danmakus/` | 弹幕 |
| `bilibili/videos/` | 转码音画片段 |

在「存储」栏打开「缓存管理」可以分别查看和清理封面、弹幕、视频。三类缓存共用一个上限，默认为 128 MiB，可以在同一页修改。

## 常用串口命令

通过 UART0 以 115200 波特率发送命令。输入 `ap_cmd app` 查看完整用法。

```text
ap_cmd app config
ap_cmd app play /sd0/box86.mp4
ap_cmd app scan wifi
ap_cmd app scan server
ap_cmd app cache
```

## 代码来源

固件基于 BOX86 模板和 Beken Armino SMP，界面用 LVGL v9 绘制。B 站 API 的签名和部分解析代码来自 YuzukiHD/zephyr-components。H.264 软件解码使用 h264bsd。[B 站 API 代码来源](ap/bilibili/api/README.md) · [h264bsd](ap/bilibili/platform/media/decoder/README.md)
