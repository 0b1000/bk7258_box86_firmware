# BOX86 Retro-Go

BOX86 Retro-Go 是面向 **BK7258 BOX86** 硬件平台的 [Retro-Go](https://github.com/ducalex/retro-go) 移植固件，将游戏库（Launcher）、GB/GBC 模拟器、NES 模拟器以及平台底层驱动集成在同一个 AP 镜像中。

## 文档导航

* **普通用户**：请阅读 [USAGE.md](USAGE.md)（烧录固件、TF 卡目录、触控按键、菜单设置与常见问题）。
* **开发者 / AI Agent**：请阅读 [DEVELOPMENT.md](DEVELOPMENT.md)（环境搭建、构建烧录、补丁工作流、性能架构与调试诊断）。

## 目标硬件与主要特性

* **显示与触控**：480×480 RGB 屏幕（顶部 `480×340` 为画面可视区，底部 `480×140` 为触控虚拟按键区），配备 CHSC5xxx 多点触控。
* **存储与音频**：支持 FAT32 格式 TF 卡加载 ROM 与持久化存档/配置；集成 32 kHz 单声道板载扬声器输出。
* **游戏核心**：内置 **GB / GBC**（gnuboy）与 **NES**（nofrendo），默认使用上游 Retro-Go 主题资源与英文界面，支持游戏内保存/读取即时存档与自定义缩放/滤波设置。
* **显示流水线**：基于 BK7258 四缓冲零拷贝 RGB 显示框架与硬件 DMA2D（清边/边框、底部按键叠加及双缓冲 SRAM 条带异步搬运），并包含无分支 32-bit SWAR 双像素混合与横向滤波优化。
* **触控与状态显示**：支持 D-pad / Joystick 两种八方向控件、A/B 与 A/B/X/Y 两种动作键布局（X/Y 支持连发），并提供可选的 `Perf stats` 帧率与 CPU 占用率覆盖显示。

## 上游依赖

* BK7258 SDK：[`sdk/bk_avdk_smp`](../../sdk/bk_avdk_smp)（固定提交 `267759c43045758aef6f9ed270ce5f4244365991`）
* Retro-Go：[`third_party/retro-go`](../../third_party/retro-go)（固定提交 `4ced120669750ca7228fd0414211430c1d923166`，平台适配通过 [patches/bk7258.patch](patches/bk7258.patch) 维护）

## 许可证

本工程遵循仓库整体协议；Retro-Go 及其内嵌组件的版权与许可证随 [third_party/retro-go](../../third_party/retro-go) 子模块提供。
