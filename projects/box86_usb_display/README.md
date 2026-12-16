# Box86 USB 副屏

此工程基于 `box86_template`。480×480 RGB LCD 通过 CherryUSB Display 协议接收 RGB565 画面，CHSC5xxx 通过 USB HID 回传单点触摸。内置扬声器和麦克风通过 USB Audio 提供给主机，板载摄像头通过 UVC 提供给主机。

## 编译和烧录

```sh
cd projects/box86_usb_display
make bk7258
make run PORT=/dev/ttyUSB0
```

合包固件位于 `build/bk7258/box86_usb_display/package/all-app.bin`。启动后可通过 `make tty PORT=/dev/ttyUSB0` 查看串口日志。LCD 上电时显示黑色，收到有效帧后更新。

## 在 Windows 10 或 11 上启用扩展屏

1. 安装 CherryUSB 提供的签名驱动 [xfz1986_usb_graphic_250224_rc_sign.exe](https://github.com/cherry-embedded/CherryUSB/tree/master/tools/display)。
2. 用数据线将 Box86 的 USB Device 口连接到电脑。显示接口的硬件 ID 为 `USB\VID_303A&PID_2986&MI_00`。接口 1 由 Windows 的 HID 触摸屏驱动处理。
3. 在 Windows 显示设置中选择这块 480×480 屏幕，设置为扩展这些显示器，并拖动窗口到副屏。拔插 USB 数据线后，可以用同样的方式验证重连。
4. 在 Box86 上点按或拖动窗口，检查触点与画面是否对齐。如果触摸被发往另一块屏幕，按 `Win+R` 运行 `MultiDigiMon.exe -touch`。按 Enter 跳过其他屏幕，等提示出现在 Box86 上时，用手指点一下 Box86。

在 Windows 的「设置 → 系统 → 声音 → 输出」中选择 **Box86 Speaker**，即可通过 Box86 内置扬声器播放。系统自带的 USB Audio 驱动支持音量和静音。固件接收 48 kHz、16 位立体声 PCM 并混成单声道，驱动板载 DAC 和 GPIO_5 功放。

在 Windows 的「设置 → 系统 → 声音 → 输入」中选择 **Box86 Microphone**。摄像头可在相机或会议软件中选择 **Box86 Camera**。麦克风在 USB 上提供 48 kHz、16 位单声道 PCM，摄像头提供 640×480、15 FPS 的 MJPEG。主机打开对应输入时，固件启动采集。

Linux 上可以用 `lsusb -d 303a:2986` 检查枚举。使用上游 xfz1986 DRM 模块时，确认其 USB 驱动绑定到显示接口 0，触摸交给 HID 驱动，音频交给 `snd-usb-audio`。[Linux 显示驱动源码](https://github.com/chuanjinpang/win10_idd_xfz1986_usb_graphic_driver_display/tree/main/linux_xfz1986_usb_graphic_driver)

## USB 传输

接口 0 为自定义类，使用 Bulk OUT `0x02` 接收数据，保留 Bulk IN `0x81` 供主机驱动识别。高速与全速的最大包长分别为 512 和 64 字节。产品字符串中的 `Fps30` 是向驱动声明的帧率上限，实测帧率取决于 USB 链路和主机驱动。

每个全帧包含 16 字节协议头和 460800 字节像素数据。头部的类型为 RGB565（0），坐标为 `(0, 0)`，宽高为 480×480，`payload_total` 为像素数据的字节数。发送端应在每个帧传输末尾产生短包。接收端校验帧类型、尺寸和长度后交给 LCD，保留上一帧直到收到下一张有效全帧。[CherryUSB Display 参考](https://github.com/cherry-embedded/CherryUSB/blob/master/demo/display/usbdisplay_template.c)

USB Audio Class 1.0 使用接口 2 控制扬声器音量和静音，接口 3 通过等时 OUT `0x04` 接收播放 PCM，接口 4 通过等时 IN `0x85` 发送麦克风 PCM。UVC 1.0 使用接口 5 控制摄像头，接口 6 通过等时 IN `0x86` 发送 MJPEG。
