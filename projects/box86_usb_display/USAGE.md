# BOX86 USB 副屏使用指南

本指南面向最终用户，说明如何刷入固件、在电脑上启用扩展屏与音视频设备，以及使用本机隐私模式。

## 1. 刷入固件

使用完整合包文件：`build/bk7258/box86_usb_display/package/all-app.bin`。

```sh
bk_loader download -r -i all-app.bin -p /dev/ttyUSB0
```

上电、USB 断开或总线挂起时屏幕显示「USB 未连接」；USB 枚举后显示「等待主机画面」，收到首帧有效画面后自动切换显示。

## 2. 在 Windows 10 / 11 上启用扩展屏与触控

1. 安装 CherryUSB 提供的签名驱动 [xfz1986_usb_graphic_250224_rc_sign.exe](https://github.com/cherry-embedded/CherryUSB/tree/master/tools/display)。
2. 用数据线将 Box86 的 USB Device 口连接到电脑（显示接口硬件 ID：`USB\VID_303A&PID_2986&MI_00`；HID 触摸屏由系统自带驱动处理）。
3. 在 Windows 显示设置中选择该 `480×480` 屏幕并设为「扩展这些显示器」，即可拖动窗口到副屏。
4. **触控校准**：如触摸输入被发往其他显示器，按 `Win+R` 运行 `MultiDigiMon.exe -touch`，按 Enter 跳过其他屏幕，提示出现在 Box86 上时轻点屏幕即可。
5. 可将 Edge 或「照片」等支持触控的应用拖到副屏，使用双指张开/合拢验证多点缩放。

## 3. 使用扬声器、麦克风与摄像头

* **扬声器**：在「设置 → 系统 → 声音 → 输出」选择 **Box86 Speaker**，音量与静音状态与本机 OSD 双向同步。
* **麦克风**：在「设置 → 系统 → 声音 → 输入」选择 **Box86 Microphone**。
* **摄像头**：在相机或会议软件中选择 **Box86 Camera**（1280×720 MJPEG，实时约 21–22 FPS，隐私占位图约 29 FPS）。
* **采集控制**：摄像头与麦克风**每次开机默认关闭**；请先在本机「隐私模式」中开启对应开关，主机打开输入后固件才开始采集。
  * 检测到摄像头但开关关闭时，电脑端仍可打开 **Box86 Camera**，画面显示「隐私模式 · 摄像头已关闭」。
  * 若开机时未检测到摄像头，本机摄像头开关灰显且不可点击，USB 也不会枚举摄像头；接入摄像头后需重启设备。

## 4. 本机隐私模式

* **呼出方式**：用两根手指同时按住屏幕任意一组对角（左上+右下，或右上+左下，每个角区占宽高 30%）约 **0.8 秒**。松开、移出角区或明显滑动会重新计时。
* **操作方式**：看到菜单后松手，点按开关控制摄像头/麦克风，拖动滑条调整亮度（10–100%）与音量（0–100%）。扬声器始终启用。
* **退出方式**：点击 **完成** 返回副屏并恢复主机触摸。上述亮度与开关设定在本次开机期间有效。

## 5. Linux 连接检查

在 Linux 上可使用以下命令确认 USB 枚举（VID:PID `303a:2986`）：

```sh
lsusb -d 303a:2986
```

使用上游 [linux_xfz1986_usb_graphic_driver](https://github.com/chuanjinpang/win10_idd_xfz1986_usb_graphic_driver_display/tree/main/linux_xfz1986_usb_graphic_driver) 时，确认显示接口 0 绑定到该驱动，触摸由 HID 驱动接管，音频由 `snd-usb-audio` 接管。
