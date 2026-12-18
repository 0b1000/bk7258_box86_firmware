# BOX86 Retro-Go

这个工程面向带 480×480 屏幕和 CHSC5xxx 触控的 BK7258 BOX86。GB/GBC、NES、游戏库和平台驱动编入同一个 AP 镜像。

## 构建与烧录

在仓库根目录更新 SDK 子模块并进入工程。构建沿用模板的 Beken 工具链、Python 依赖和 Ninja。首次构建还需要 curl、tar、patch 与 sha256sum，用于下载并校验固定提交的 Retro-Go 源码并应用补丁。

```sh
git submodule update --init --recursive
cd projects/box86_retro_go
make bk7258
make run PORT=/dev/ttyUSB0
make tty PORT=/dev/ttyUSB0
```

可烧录的文件是 `build/bk7258/box86_retro_go/package/all-app.bin`。上游固定为 `4ced120669750ca7228fd0414211430c1d923166`，补丁在 [patches/bk7258.patch](patches/bk7258.patch)。Retro-Go 及其组件的版权和许可证随构建目录中的上游源码提供。本工程使用精简的英文界面。主题、ROM 和存档放在 TF 卡。

首次从模板固件迁移时，通过串口刷写完整合包。新布局将 AP 代码区扩展到 1496 KiB，范围为 `0x154000–0x2CA000`。OTA 暂存区迁至 `0x400000–0x780000`，原暂存区中的升级包需重新准备，应用内升级暂不开放。用户配置保留在 `0x3EB000–0x3FA000`，EasyFlash、RF 校准和系统网络数据也保留原地址。烧录只更新合包覆盖的区间。

## TF 卡与屏幕按键

把有权使用的 ROM 复制到 FAT32 TF 卡。建议先使用 ASCII 文件名。

```text
roms/gb/
roms/gbc/
roms/nes/
retro-go/config/
retro-go/saves/
```

用方向控件切换游戏分类或选择条目，A 确认，B 返回。游戏中可同时按方向和动作键。Start 和 Select 位于底部，MENU 打开暂停菜单。入库前可以从 MENU → Launcher options → Refresh TF card 重新挂载和刷新卡。游戏内的暂停菜单可保存、载入和退出游戏。

在游戏库按 MENU，或在游戏中打开 MENU → Options，可分别切换 **Touch direction** 和 **Touch action keys**。默认是十字键（D-pad）和 A/B 两键。也可选虚拟摇杆（Joystick）和 A/B/X/Y 四键。两项即时生效，退出 Options 时会写入 TF 卡的全局配置，换游戏和重启后继续使用。

十字键和摇杆均支持八方向。十字键方向区的四个斜角分别同时按下相邻的两个方向，可滑动切换，并与另一手指按住的动作键组合。

面键按 Xbox 方位排列。A 在下，B 在右，四键模式另有左侧 X 和上方 Y。GB/GBC 和 NES 中，长按 X 连发 B，长按 Y 连发 A。普通 A/B 长按保持该键按下。

## 串口诊断

默认波特率为 115200。在 CP 串口终端使用 `ap_cmd` 转发到 AP。

```text
ap_cmd retro
```

运行 `ap_cmd retro` 可查看 TF 卡状态、可用堆和 PSRAM。

当前上板验证覆盖 Retro-Go 冷启动、屏幕驱动及触控探测、TF 卡挂载和配置读取、32 kHz 扬声器后端初始化。
