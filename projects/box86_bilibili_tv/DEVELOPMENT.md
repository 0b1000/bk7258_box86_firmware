# BOX86 Bilibili TV 开发指南

本文档面向开发者与 AI Agent，用于快速配置构建环境、理解目录结构、使用辅助脚本与串口调试命令。

## 1. 环境依赖（Ubuntu 22.04）

```sh
# 1) 安装系统构建工具与 ARM 交叉工具链
sudo apt install git make cmake ninja-build python3 \
  gcc-arm-none-eabi binutils-arm-none-eabi libnewlib-arm-none-eabi \
  libstdc++-arm-none-eabi-newlib

# 2) SDK 默认查找 /opt/gcc-arm-none-eabi-10.3-2021.10/bin
sudo ln -sT /usr /opt/gcc-arm-none-eabi-10.3-2021.10

# 3) 在仓库根目录创建并激活 .venv，安装 Python 依赖
uv venv .venv
. .venv/bin/activate
uv pip install pycryptodome click future click-option-group \
  'cryptography>=40' Jinja2 PyYAML cbor2 intelhex pyserial Pillow

# 4) 初始化子模块
git submodule update --init --recursive
```

## 2. 构建、烧录与串口监视

```sh
cd projects/box86_bilibili_tv

# 编译（输出 build/bk7258/box86_bilibili_tv/package/all-app.bin）
make bk7258

# 编译 + 烧录 + 打开串口监视器（默认 115200，Ctrl+] 退出）
make bk7258 run tty PORT=/dev/ttyUSB0

# 单独打开串口监视器
make tty PORT=/dev/ttyUSB0
```

## 3. 目录与模块索引

```text
projects/box86_bilibili_tv/
├── CMakeLists.txt / Makefile / pj_config.mk
├── partitions/bk7258/          # auto_partitions.csv、ram_regions.csv
├── cp/                         # CP 启动入口
├── fonts/                      # bili-cjk-14.bin、NOTO-OFL.txt 与说明
├── tools/
│   ├── mjpeg_server.py         # 局域网 FFmpeg 转码与服务发现（TCP 8765 / UDP 8766）
│   └── build_cjk_font.py       # 生成中文字体 bili-cjk-14.bin
└── ap/
    ├── CMakeLists.txt
    ├── ap_main.c               # AP 初始化与 `app` CLI
    ├── app_ui.{c,h}            # LVGL v9 界面
    ├── lv_conf_bilibili_v9.h   # LVGL v9 配置（说明见 ap/LVGL9_CONFIG.md）
    ├── bili_wifi_sdk_compat.c  # Wi-Fi SDK 适配
    ├── bsp/                    # lcd_box86、lcd_backlight、tp_chsc5xxx
    └── bilibili/               # api / platform (media/decoder, net, storage) / ui
```

## 4. 串口调试命令

UART0（`115200` 波特率）通过 `ap_cmd app` 转发至 AP，运行 `ap_cmd app` 查看完整命令列表：

```text
ap_cmd app config
ap_cmd app play /sd0/box86.mp4
ap_cmd app scan wifi
ap_cmd app scan server
ap_cmd app cache
```

## 5. 开发与验证要点

* 勿直接修改 `sdk/bk_avdk_smp` 子模块。
* 涉及转码协议或服务发现改动时，确认防火墙允许 TCP `8765` 与 UDP `8766`，并检查与 [tools/mjpeg_server.py](tools/mjpeg_server.py) 的兼容性。
* 涉及 LVGL v9 裁剪/字体改动时，参考 [ap/LVGL9_CONFIG.md](ap/LVGL9_CONFIG.md) 与 [fonts/README.md](fonts/README.md)。
* 提交前确认 `make -C projects/box86_bilibili_tv bk7258` 编译通过，并在目标板上通过串口核对启动与 `ap_cmd app config` / `cache` 状态。
