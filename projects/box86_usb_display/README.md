# BOX86 USB 副屏（`box86_usb_display`）

BOX86 USB 副屏是基于 `box86_template` 构建的 BK7258 多功能 USB 复合设备固件，通过单根 USB 数据线为电脑提供扩展触控屏幕、扬声器、麦克风与摄像头。

## 文档导航

* **普通用户**：请阅读 [USAGE.md](USAGE.md)（刷入固件、Windows/Linux 连接设置、触控校准、隐私模式与音视频使用）。
* **开发者 / AI Agent**：请阅读 [DEVELOPMENT.md](DEVELOPMENT.md)（构建烧录、目录模块索引、USB 接口与协议规范、串口调试与验证清单）。

## 核心特性

* **USB 扩展显示**：480×480 RGB666 LCD 通过 CherryUSB Display 协议接收主机 RGB565 画面，经 **MUSB DMA Mode 1** 零拷贝直写 PSRAM 帧缓冲（每帧中断从约 900 次降至约 3 次）。
* **五点触控回传**：CHSC5432 电容触控（I2C1 400 kHz）通过 USB HID 向主机同时上报最多 5 个触点，活跃态 250 Hz 轮询。
* **USB 音频输出与输入**：
  * **Box86 Speaker**（UAC 2.0）：48 kHz、16 位立体声 PCM 混音为单声道，驱动板载 DAC 与 `NS4150B` 功放（`GPIO_5`），支持与主机双向同步音量/静音。
  * **Box86 Microphone**（UAC 1.0）：48 kHz、16 位单声道 PCM 采集。
* **USB 摄像头**：**Box86 Camera**（UVC 1.0，GC2145）提供 **1280×720 MJPEG** 视频流（UVC 声明 30 FPS，GC2145 实时实测约 21–22 FPS，隐私占位图约 29 FPS；开机自动探测，未接入摄像头时不枚举）。
* **本机隐私模式**：双指按住对角可调出本机 OSD，独立控制摄像头、麦克风开关以及屏幕亮度（MT9201 PWM）与扬声器音量。
