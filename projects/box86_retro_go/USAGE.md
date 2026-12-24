# BOX86 Retro-Go 使用指南

本指南面向最终用户，说明如何刷入固件、准备 TF 卡以及在 BOX86 设备上使用 Retro-Go。

## 1. 刷入固件

使用构建产出的完整合包文件：`build/bk7258/box86_retro_go/package/all-app.bin`。

通过串口烧录（以 `/dev/ttyUSB0` 为例）：

```sh
bk_loader download -r -i all-app.bin -p /dev/ttyUSB0
```

> **从模板固件首次迁移提醒**：本固件使用扩展后的分区布局（AP 代码区 1496 KiB，位于 `0x154000–0x2CA000`；OTA 区位于 `0x400000–0x780000`）。用户配置区（`0x3EB000–0x3FA000`）、EasyFlash、RF 校准与网络数据保留原地址不变，应用内 OTA 升级暂未开放。

烧录完成后设备会自动重启并进入 Retro-Go 游戏库（Launcher）。

## 2. 准备 TF 卡

请使用 **FAT32** 格式的 TF 卡，将你有权使用的 ROM 放入对应目录（建议优先使用 ASCII 文件名）：

```text
/
├── roms/
│   ├── gb/       # Game Boy ROM
│   ├── gbc/      # Game Boy Color ROM
│   └── nes/      # NES ROM
└── retro-go/
    ├── config/   # 自动生成：全局与各模拟器设置
    └── saves/    # 自动生成：游戏即时存档
```

如果开机后插入或更换了 TF 卡，可在游戏库中按住 **SELECT** 再点 **MENU** 打开 **Options**，然后选择 **Launcher options → Refresh TF card** 重新挂载并刷新列表（游戏库中单按 **MENU** 为 **About**）。

## 3. 屏幕按键与基本操作

屏幕底部 `140px` 区域为多点触控虚拟按键，支持方向与动作键同时按下。

* **基础操作**：方向区切换分类/选择游戏，**A** 确认，**B** 返回，**MENU** 打开菜单，**SELECT** / **START** 位于底部栏。
* **方向控件（8 方向）**：默认十字键（**D-pad**），可切换为虚拟摇杆（**Joystick**）。四个斜角支持同时触发相邻方向并可滑动切换。
* **动作按键（Xbox 布局）**：A 在下、B 在右；四键模式下额外提供左侧 **X** 与上方 **Y**。
  * 在 GB/GBC 与 NES 中：**长按 X 连发 B**，**长按 Y 连发 A**；普通 A/B 长按保持按下状态。

## 4. USB 手柄操作（可选）

支持即插即用 **USB 手柄（有线 / 2.4G 无线接收器）**（兼容 Xbox 360 / XInput 协议及部分 HID / Switch 手柄），可与屏幕触控按键同时使用；拔出手柄或接收器会自动清空按键状态，不会卡键。

* **自动全屏**：默认检测到手柄接入后自动隐藏底部 `140px` 虚拟按键，将画面扩展为 `480×480`（游戏库原生重绘，游戏内按 `Scaling` 比例显示）。
  * 全屏时**轻触屏幕**可临时唤回底部虚拟按键（首次轻触不会误触按键）；再按任意手柄按键自动恢复全屏；拔出手柄自动恢复 `480×340`。
  * 如需在接入期间始终保留虚拟按键，可在 `Options` 中将 **Auto-hide keys** 设为 `Off`。

| 手柄按键 | 对应功能 |
| --- | --- |
| 十字键 / 左摇杆 | 方向控制（带死区） |
| **A** / **B** | 确认 / 返回（游戏内 A / B） |
| **X** / **Y** | 游戏内连发 **B** / **A** |
| **LB** / **RB** | 左 / 右肩键（L / R） |
| **View** / **Menu** | **SELECT** / **START** |
| **Home** | 打开 Retro-Go 菜单（**MENU**） |
| **L3** / **R3** | 打开选项（**Option**） |

> 串口调试也可通过 `ap_cmd retro gp`、`ap_cmd retro lsusb`、`ap_cmd retro rumble` 查看手柄状态或测试震动。

## 5. 菜单与常用设置

在游戏库按住 **SELECT** 再点 **MENU**，或在游戏中点击 **MENU → Options**，常用选项如下：

| 选项 | 说明 |
| --- | --- |
| **Brightness / Volume / Audio out** | 调整屏幕背光亮度、音量与音频输出 |
| **Touch direction** | 切换 `D-pad` 与 `Joystick` |
| **Touch action keys** | 切换 `A/B` 与 `A/B/X/Y` |
| **Auto-hide keys** | 接入 USB 手柄时是否自动隐藏底部虚拟按键并全屏显示（默认 `On`） |
| **Perf stats** | 开关底部 `MENU` 与 `SELECT`/`START` 之间的性能统计（`On` / `Off`） |
| **Scaling** | 仅游戏内显示：`Off` / `Fit` / `Full` / `Zoom` |
| **Filter** | 仅游戏内显示：`Off` / `Horiz` / `Vert` / `Both` |
| **Border / Speed** | 仅游戏内显示：边框与速度设置 |
| **Reset settings** | 恢复默认设置 |

* **设置持久化**：上述选项修改后即时生效，退出 `Options` 时写入 TF 卡 `retro-go/config/`，切换游戏与重启后会自动重新读取。
* **游戏存档**：在游戏中点击 **MENU** 可打开暂停菜单进行 `Save`、`Load`、`Reset` 或 `Exit` 回到游戏库。

## 6. 常见问题

* **插入 TF 卡但看不到游戏？**  
  确认 TF 卡为 **FAT32** 格式、ROM 位于 `roms/gb/`、`roms/gbc/` 或 `roms/nes/` 目录，并在 Launcher 中执行 **Refresh TF card**。
* **没有声音？**  
  检查 **MENU → Options** 中的 `Volume` 是否大于 0、`Audio out` 是否为板载扬声器（`Speaker`）。
* **插上手柄后想继续显示屏幕虚拟按键或 `Perf stats`？**  
  可先轻触屏幕临时唤回，或在 **MENU → Options** 中将 **Auto-hide keys** 改为 `Off`。
