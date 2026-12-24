# BK7258 BOX86 Firmware

面向 [**BK7258 BOX86**](https://oshwhub.com/0x00ff/project_nokbxhvy)（480×480 RGB LCD、CHSC5xxx 电容触控、16 MiB PSRAM）的独立固件聚合仓库。上游 [`bekencorp/bk_avdk_smp`](https://github.com/bekencorp/bk_avdk_smp) 与 [`ducalex/retro-go`](https://github.com/ducalex/retro-go) 均以只读 Git 子模块形式引用，不直接修改上游源码。

## 文档导航

* **普通用户**：请阅读 [USAGE.md](USAGE.md)（各固件产出路径、烧录方法与各子项目使用入口）。
* **开发者 / AI Agent**：请阅读 [DEVELOPMENT.md](DEVELOPMENT.md)（仓库结构、子模块同步、环境依赖、构建规范与 SDK 升级流程）。

## 子项目一览

| 项目 | 说明 |
| --- | --- |
| [projects/box86_retro_go](projects/box86_retro_go/README.md) | Retro-Go 移植固件（GB/GBC、NES、Launcher、触控虚拟按键与零拷贝 DMA2D 显示） |
| [projects/box86_usb_display](projects/box86_usb_display/README.md) | USB 复合副屏固件（显示、5 点触控、扬声器、麦克风、摄像头与隐私模式） |
| [projects/box86_usb_host_probe](projects/box86_usb_host_probe/README.md) | USB Host 探测工具（Probe / MSC U 盘 / XInput & HID 手柄测试与 Rumble 震动） |
| [projects/box86_bilibili_tv](projects/box86_bilibili_tv/README.md) | Bilibili 播放器固件（在线浏览/搜索、PC 转码播放、本地 MP4/MOV 与 USB 共享存储） |
| [projects/box86_template](projects/box86_template/README.md) | 干净可复制的新工程启动模板（LVGL v8 + 预配板级 BSP 与常用外设） |
| [projects/box86_factory_test](projects/box86_factory_test/README.md) | 86-Box 工厂测试固件与板级验证 BSP |
| [projects/widgets_v9](projects/widgets_v9/README.md) | LVGL v9 示例工程 |

## 上游子模块

* `sdk/bk_avdk_smp`：BK7258 SMP SDK（当前固定提交 `267759c43045758aef6f9ed270ce5f4244365991`）
* `third_party/retro-go`：Retro-Go 上游源码（当前固定提交 `4ced120669750ca7228fd0414211430c1d923166`）
