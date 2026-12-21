# BOX86 USB 副屏开发指南

本文档面向开发者与 AI Agent，用于快速上手构建、理解模块结构、USB 协议细节及串口调试命令。

## 1. 构建、烧录与串口监视

```sh
cd projects/box86_usb_display

# 编译（输出 build/bk7258/box86_usb_display/package/all-app.bin）
make bk7258

# 烧录并重启
make run PORT=/dev/ttyUSB0

# 打开串口监视器（默认 115200，Ctrl+] 退出）
make tty PORT=/dev/ttyUSB0
```

也支持组合目标：`make bk7258 run tty PORT=/dev/ttyUSB0`。

## 2. 目录与模块索引

```text
projects/box86_usb_display/
├── CMakeLists.txt / Makefile / pj_config.mk
├── partitions/bk7258/          # auto_partitions.csv、ram_regions.csv
├── cp/                         # CP 启动入口
└── ap/
    ├── CMakeLists.txt
    ├── ap_main.c               # AP 初始化与 `privacy` CLI 注册
    ├── bsp/                    # lcd_box86、lcd_backlight、tp_chsc5xxx
    ├── assets/                 # usb_camera_privacy.jpg（隐私画面静态资源）
    ├── usb_display.{c,h}       # CherryUSB Display 零拷贝接收、480 MHz 主频投票与 LCD 刷屏
    ├── usb_dma.{c,h}           # EP2 OUT MUSB DMA Mode 1 包装与 D-Cache 一致性维护
    ├── usb_touch.{c,h}         # CHSC5432（400 kHz I2C1）→ USB HID 5 点触控上报
    ├── usb_audio.{c,h}         # UAC 2.0 扬声器 & UAC 1.0 麦克风（批处理环形缓冲与移位增益）
    ├── usb_camera.{c,h}        # UVC 1.0 1280×720 MJPEG 采集与开机探测（GC2145 等）
    ├── usb_camera_privacy.S    # 内嵌 1280×720 隐私占位 JPEG（18 KB）
    ├── usb_osd.{c,h}           # 本机隐私菜单 OSD 与亮度/音量双向同步（32 位成对填充）
    ├── usb_osd_art.h           # OSD 位图/字体资源
    └── usb_panel.{c,h}         # 状态画面（「USB 未连接」「等待主机画面」）
```

## 3. USB 复合设备接口与协议规范

| 接口 | 功能 | 协议与端点 | 说明 |
| --- | --- | --- | --- |
| Interface 0 | 显示 | 自定义类，Bulk OUT `0x02`、Bulk IN `0x81` | HS MPS=512、FS MPS=64；EP2 OUT 采用 MUSB DMA Mode 1 零拷贝直写 PSRAM（每帧中断 ~3 次）；产品字符串 `Fps30` |
| Interface 1 | 触摸 | USB HID | CHSC5432 多点触控（I2C1 400 kHz，最多 5 点） |
| Interface 2 / 3 | 扬声器 | UAC 2.0，Int IN `0x87`（音量/静音通知）、Iso OUT `0x04` | 48 kHz 16-bit 立体声 PCM，混单声道驱动 DAC + `NS4150B`（`GPIO_5`） |
| Interface 4 / 5 | 麦克风 | UAC 1.0，Iso IN `0x85` | 48 kHz 16-bit 单声道 PCM |
| Interface 6 / 7 | 摄像头 | UVC 1.0，Iso IN `0x86` | `bInterval=1`、MPS=512、160 KB 帧缓冲；1280×720 MJPEG（声明 30 FPS，GC2145 实测实时 ~21–22 FPS，隐私画面 ~29 FPS；仅开机检测到摄像头时枚举） |

* **显示帧格式**（参考 [CherryUSB usbdisplay_template.c](https://github.com/cherry-embedded/CherryUSB/blob/master/demo/display/usbdisplay_template.c)）：
  * 每帧 = `16` 字节协议头 + `460800` 字节 RGB565 像素数据。
  * 头部：类型 `0`（RGB565）、坐标 `(0, 0)`、宽高 `480×480`、`payload_total = 460800`。
  * 发送端应在帧尾产生短包；接收端校验类型、尺寸与长度后提交 LCD，保留上一帧直到收到下一有效全帧。

## 4. 串口控制与调试

默认波特率 `115200`，在 CP 串口通过 `ap_cmd privacy` 控制与查询隐私菜单设置（开关接受 `on` / `off`）：

```text
ap_cmd privacy status
ap_cmd privacy menu on
ap_cmd privacy camera on
ap_cmd privacy mic off
ap_cmd privacy brightness 45
ap_cmd privacy volume 30
ap_cmd privacy menu off
ap_cmd usb_audio
```

## 5. 性能优化与硬件配置要点

* **主频与内存**：`ap_main.c` 为 `PM_DEV_ID_USB_1` 补投 `PM_CPU_FRQ_480M`；`ap/config/bk7258_ap/config` 关闭 `CONFIG_TASK_STACK_IN_PSRAM`（任务栈回到片上 SRAM）与 `CONFIG_MEM_DEBUG`，开启 `CONFIG_SUPPORTED_IMAGE_MAX_720P=y` 并将 `CONFIG_JPEG_FRAME_SIZE` 扩至 `163840`。
* **外设总线**：`I2C1`（CHSC5432 与 GC2145 复用）统一运行于 `400 kHz`。
* **链路包装**：`ap/CMakeLists.txt` 通过 `-Wl,--wrap=` 拦截 `usbd_ep_open`、`usbd_ep_close`、`usbd_ep_start_read`、`rb_write`、`rb_read`，未修改 `sdk/bk_avdk_smp` 子模块。

## 6. 变更验证清单

* `make -C projects/box86_usb_display bk7258` 编译通过。
* 涉及 USB 描述符/显示/触控/音频/摄像头改动时，确认上板枚举（`USB\VID_303A&PID_2986` 或 `lsusb -d 303a:2986`）、首帧显示、触控对齐及 `ap_cmd privacy status` 正常。
* 勿直接修改 `sdk/bk_avdk_smp` 子模块。
