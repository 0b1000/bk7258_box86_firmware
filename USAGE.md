# BK7258 BOX86 Firmware 使用指南

本仓库产出多个可直接刷入 **BK7258 BOX86** 的独立固件合包（`all-app.bin`）。

## 1. 通用烧录方法

连接 BOX86 串口（以 `/dev/ttyUSB0` 为例），使用 `bk_loader` 或 [BKFIL](https://dl.bekencorp.com/tools/bkfil/v4) 刷入对应项目的 `all-app.bin`：

```sh
bk_loader download -r -i all-app.bin -p /dev/ttyUSB0
```

烧录完成后设备会自动重启。各固件默认串口波特率均为 `115200`。

## 2. 固件产出与使用说明入口

| 固件 | 合包路径 | 用户使用指南 |
| --- | --- | --- |
| **Retro-Go 掌机模拟器** | `projects/box86_retro_go/build/bk7258/box86_retro_go/package/all-app.bin` | [projects/box86_retro_go/USAGE.md](projects/box86_retro_go/USAGE.md) |
| **USB 副屏（含音视频/摄像头）** | `projects/box86_usb_display/build/bk7258/box86_usb_display/package/all-app.bin` | [projects/box86_usb_display/USAGE.md](projects/box86_usb_display/USAGE.md) |
| **Bilibili 播放器** | `projects/box86_bilibili_tv/build/bk7258/box86_bilibili_tv/package/all-app.bin` | [projects/box86_bilibili_tv/USAGE.md](projects/box86_bilibili_tv/USAGE.md) |
| **启动模板示例** | `projects/box86_template/build/bk7258/box86_template/package/all-app.bin` | [projects/box86_template/USAGE.md](projects/box86_template/USAGE.md) |
| **工厂测试固件** | `projects/box86_factory_test/build/bk7258/box86_factory_test/package/all-app.bin` | [projects/box86_factory_test/README.md](projects/box86_factory_test/README.md) |
