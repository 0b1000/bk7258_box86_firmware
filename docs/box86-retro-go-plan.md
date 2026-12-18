# BOX86 Retro-Go 移植规划

首版从 `projects/box86_template` 建立独立工程 `projects/box86_retro_go`，在 BK7258 上交付 Retro-Go 游戏库、GB/GBC 与 NES 模拟器、板载声音、TF 卡存档和屏幕虚拟按键。用户开机后可以全程用触屏选游戏、游玩和退出。GB/GBC 与 NES 是本规划采用的首版范围。

## 基线与优先验证项

| 已核对的基线 | 对实现的影响 |
| --- | --- |
| BOX86 模板走 `make bk7258`，合包输出 `all-app.bin`。原厂 SDK 锁定在 `267759c4`，项目采用只读 SDK 子模块。 | 新工程继承 AP/CP 构建、板级引脚、分区和烧录入口，所有适配放在新工程或 Retro-Go 移植补丁中。 |
| LCD 为 480×480，控制器接收 RGB565、面板输出 RGB666。模板使用 LVGL v8 和两个显示缓冲。 | 复用 LCD 时序、背光和显示驱动，由 Retro-Go 输出统一画面。别再分配一套 LVGL 游戏帧缓冲。 |
| `box86_usb_display` 已实现 CHSC5xxx 多点触控。驱动按五个触点槽位读帧，保留 `track_id`，USB 输出按触点 ID 比较前后帧并补发释放。 | 新工程复用多点采集、坐标变换和触点快照处理，将快照交给 Retro-Go 虚拟键映射。 |
| 模板支持 TF/SDIO、FatFs、VFS 和板载音频。产测覆盖 `1:` 读写和 16 kHz、16 位单声道扬声器播放。 | 借用产测的卡检测、挂载和 PA 初始化。为 Retro-Go 单独验证文件接口与游戏采样率。 |

上游参考提交为 `4ced120669750ca7228fd0414211430c1d923166`。其构建依赖 ESP-IDF，运行层也有 ESP 与 SDL 分支，BOX86 需要实现独立平台后端。复用上游 Launcher、GUI、存储路径约定和核心封装。SDK 工程用明确的源文件清单引入选定模块，锁定上游版本并保存可审阅的移植补丁。保留 Retro-Go GPLv2 声明和各组件许可证，分发固件前核查组合固件所用 SDK 库的条款及对应源码交付方式。 [模板说明](../projects/box86_template/README_CN.md) · [产测说明](../projects/box86_factory_test/README_CN.md) · [USB Display 触摸驱动](../projects/box86_usb_display/ap/bsp/tp_chsc5xxx.c) · [触点快照与释放](../projects/box86_usb_display/ap/usb_touch.c) · [Retro-Go 源码](https://github.com/ducalex/retro-go/tree/4ced120669750ca7228fd0414211430c1d923166)

## 工程与运行模型

```text
projects/box86_retro_go/
  CMakeLists.txt、Makefile、pj_config.mk      SDK 构建与烧录入口
  cp/、partitions/                          沿用模板的 CP 和分区起点
  ap/bsp/                                  模板 LCD、背光及 USB Display 多点触摸采集
  ap/retro_go_port/                        平台、显示、存储、音频、输入
  ap/retro_go_port/input/                  虚拟键、触点状态与按键映射
  third_party/retro-go/                    固定上游源码
  patches/                                 上游适配补丁
```

游戏库、GB/GBC 和 NES 静态链接到同一 AP 镜像。上游 `launcher` 与 `retro-core` 各有 `app_main`，由启动参数和 OTA 应用分区完成跳转。BOX86 由 `ap_main.c` 初始化 SDK，再启动专门的 Retro-Go 任务。适配 `rg_system_have_app()`，使用编译进镜像的核心表决定游戏库显示哪些系统。复用 `rg_system_reinit()` 可复用的音频和回调设置，同时显式切换 ROM 路径、配置命名空间、状态回调和启动标志。将 `rg_system_switch_app()` 的退出式流程改成运行调度请求，且同步调整依赖其 `noreturn` 语义的调用点。启动器和两个核心各自的循环都需在安全边界退出，回收到同一调度任务。 [上游系统接口](https://github.com/ducalex/retro-go/blob/4ced120669750ca7228fd0414211430c1d923166/components/retro-go/rg_system.c) · [retro-core 入口](https://github.com/ducalex/retro-go/blob/4ced120669750ca7228fd0414211430c1d923166/retro-core/main/main.c)

按「游戏库 → 加载 → 游戏 → 暂停或退出 → 游戏库」实现状态机。进入游戏前验证 ROM，失败时关闭句柄并带错误信息返回列表。退出时先停止产生新帧与 PCM，完成待写存档，释放核心与 ROM 内存，再恢复 Launcher 的配置命名空间和界面。显示与触摸由设备级任务持有，跨游戏保持运行。清除暂停键的边沿事件，要求相关键释放后再响应，避免从游戏退出时误打开下一项。冷启动默认进入游戏库，续玩由用户触发，损坏存档可回到游戏库重新选择。

平台层使用 BK RTOS 和 SDK 接口实现单调微秒计时、任务、同步、日志、重启、内存统计及分配。核对 tick、毫秒与微秒换算，保留游戏循环所需的喂狗和让出调度时机。内存分配区分实时小缓冲、LCD/DMA 缓冲以及 ROM、图片和状态大块。用 AP 的 LCD/TF/扬声器建立首版基线，网络、更新器等上游页面随对应功能关闭。

| 模块 | 实施与完成条件 |
| --- | --- |
| 构建 | 复制模板工程结构，修改工程名，通过 Armino CMake 编入 Launcher、`gnuboy`、`nofrendo` 及需要的图像、压缩等库。检查交叉编译警告、链接 `app.map`、AP/CP 分区实际占用和合包。维护可从干净检出构建的 README。 |
| 显示 | 复用 `lcd_box86.c`、`lcd_backlight.c` 与 `bk_display_flush()`。适配 `rg_display`，覆盖游戏表面提交和 Launcher/菜单矩形更新。游戏合成器将画面等比缩放到有效视口，再绘制虚拟键，统一提交到 RGB LCD。先用 CPU 最近邻，测得瓶颈后再测 DMA2D。用色条、彩色调色板和细线校验 RGB565 字节序、NES 调色板、stride 和裁剪。 |
| 缓冲所有权 | 由一个显示任务持有 LCD。前台扫描中和驱动排队中的缓冲，在对应归还回调前保持只读。游戏仅允许有限在途帧，繁忙时跳过新的视频提交，保持模拟步进和 PCM 供给。确认 PSRAM 缓冲可由 LCD 读取，按 SDK 路径处理对齐及必要的 Cache 同步。 |
| TF 和存档 | 用 `GPIO_6` 检卡，挂载 FatFs。优先探测 SDK VFS 对 Retro-Go 与核心所用 `fopen`、目录遍历、`stat`、`rename` 和同步的覆盖。若 libc 与 VFS 无法直接衔接，在实际文件调用边界适配 FatFs，包括核心内直调。支持 FAT32，检查 LFN 和中文路径。复用 `/roms/gb`、`/roms/gbc`、`/roms/nes`、`/retro-go/saves` 与 `/retro-go/config`。无卡、卡满、只读、拔卡时报告状态，禁止误写失效句柄。存档采用同目录临时文件、同步及可恢复的替换流程，对目标已存在和中途断电分别验证。 |
| 音频 | 将上游 PCM 接到 `audio_play` 板载扬声器后端，复用产测的 DAC 配置与 `GPIO_5` PA。核对源 PCM 声道、采样率和芯片实际支持值，必要时降混或重采样。用有界 PCM 环形缓冲和独立线程供数，处理部分写入、欠载静音与退出静音。测空闲和 TF 扫描时的连续性。 |

## 屏幕虚拟按键

移植 `box86_usb_display` 的 CHSC5xxx 采集部分，保留 I2C1、GPIO 中断、接触期间的轮询及坐标裁剪与镜像。将目前取自 `USB_TOUCH_MAX_CONTACTS` 的五点上限改由移植后的 BSP 定义。在原驱动将整帧分发给 USB OSD 和 HID 的位置，改为发布本机像素坐标下的活动触点快照，交给 Retro-Go 输入层。

沿用 `usb_touch_submit()` 取活动触点的方法，以 `track_id` 比较前后快照。某个 ID 消失时仅释放其对应按键，空帧释放该来源的全部按键。队列满时优先交付最新快照，保留必要的短按事件。读取失败、退出当前输入模式或触摸驱动关闭时清除触屏状态，避免粘键。平台接通阶段用现有支持多点的 BOX86 屏幕回归坐标、两指独立释放和静止长按。

480×480 首版布局左侧为方向区，右侧为 A/B，底部 Start/Select，角落保留菜单入口。方向区支持滑动换向和斜向。两个独立触点可同时按方向与 A/B，任意一指释放后另一指保持。图形绘制、按下高亮和命中测试共用同一组矩形或区域定义。游戏时预留键位空间并等比显示，支持通过菜单隐藏虚拟键，触屏保留恢复入口。暂停和 Launcher 读取同一输入系统，靠方向与确认操作，并提供触屏选择 ROM、存读档的路径。

输入层将触摸写入状态快照，再映射为 `RG_KEY_*` 供 `rg_input_read_gamepad()` 读取。对相反方向同时出现采用中性策略，菜单和选项按边沿触发。若短按发生在两个模拟帧之间，用有界事件或锁存位保留有效按下。触摸回调只投递状态，由输入任务完成映射，避免持锁访问显示、文件系统或 UI。 [上游输入定义](https://github.com/ducalex/retro-go/blob/4ced120669750ca7228fd0414211430c1d923166/components/retro-go/rg_input.h)

## 资源、里程碑与验收

模板 Flash 表给 AP 分配 1224 KiB 的代码分区，现有 `app.map` 的 AP 可链接 Flash 区为 `0x120000`，约 1152 KiB。工作区已有模板产物的 AP `app.bin` 为 727,080 字节，CP 为 1,000,716 字节，仅作估算基线。每次加入核心或字体后按链接区、打包膨胀和 AP/CP 分区共同复核，保留 OTA 和系统区。首版以 AP/CP 合包有效、各代码区预留至少 64 KiB 为规划目标，按测量校准。 [Flash 分区](../projects/box86_template/partitions/bk7258/auto_partitions.csv)

板级配置为 16 MiB PSRAM，模板 `AP_PSRAM_HEAP` 仅 640 KiB，显示 slab 为 `0x570000`。一张 480×480 RGB565 全屏帧为 450 KiB，两张为 900 KiB，优先由显示 slab 承担。记录 AP SRAM/PSRAM 峰值、最大可用连续块、各任务栈低水位和显示 slab 使用量，再按 ROM 峰值、载入状态、画面合成等数据调整新工程 `ram_regions.csv`。AP/CP 共用的区域、显示 slab、DMA 可达性、Cache 配置和 PSRAM 掉电策略须一起核对。 [RAM 分区](../projects/box86_template/partitions/bk7258/ram_regions.csv)

| 阶段 | 产物与通过条件 | 估时 |
| --- | --- | --- |
| M0 板级探测 | 模板基线构建与上板记录，确定 ROM/存档实际文件 API 和音频可用采样率。 | 3–5 人日 |
| M1 平台接通 | 新工程完成合包，LCD 色条/异步刷新、TF 读写、音频播放和计时可通过串口复现。接入现有多点采集并回归双指快照、坐标和独立释放，产出内存与体积基线。 | 4–6 人日 |
| M2 游戏链路 | Launcher 扫卡，可启动 GB/GBC 与 NES 并无重启地返回。完成音画、存读档、SRAM、错误 ROM 恢复和多轮切换检查。 | 5–8 人日 |
| M3 触屏交付 | 实装虚拟按键，游戏中支持方向+A/B，覆盖多点按住、独立释放和菜单切换。虚拟按键开发可与 M2 中互不依赖的工作并行。 | 5–8 人日 |
| M4 实机验收 | 完成性能及异常矩阵，交付可重现构建说明、TF 目录示例、按键说明、兼容性矩阵和可烧录合包。 | 3–5 人日 |

估时共 20–32 人日，假设已有一块可烧录的 BOX86，配有已在 `box86_usb_display` 中验证过多点触控的屏幕，并备有 FAT32 TF 卡。M0 若遇到板级适配问题，按实测结果单独调整排期。

| 验收项 | 约定与测量方式 |
| --- | --- |
| 构建与冷启动 | 在锁定的 SDK、上游源码和工具链上从干净检出执行 `make bk7258`，生成 `build/bk7258/box86_retro_go/package/all-app.bin`。烧录后有卡进入游戏库，无卡提示插卡并能刷新。 |
| 游戏与存档 | 用有再分发许可的 ROM 覆盖 GB、GBC 和 NES，并记录 ROM 版本。每类可启动、暂停、存档、读档、退出和再进入，GB/GBC SRAM 断电后读回。坏 ROM、卡满、只读及拔卡均能恢复到可重试状态，拔卡期间旧存档可读性按文件系统故障场景单独记录。 |
| 触屏 | 至少 50 次方向+A/B 双指组合与换向，先后释放两指时无粘键或误释放。覆盖边缘划出、队列溢出与暂停菜单切换。 |
| 延迟与音画 | 在同一批参考 ROM 上以原生时序运行。以 60 Hz ROM 为例，五分钟稳定区间的模拟平均帧率目标为原生速率的 ±2%，稳定后 PCM 欠载计数为 0。触摸到可见画面变化的 P95 初始目标为 80 ms，用高帧率摄影，辅以触摸帧、输入发布和 LCD 提交的时间戳定位耗时。 |
| 长稳与资源 | 各选一款 GB/GBC 和 NES ROM 连续游玩至少 30 分钟，观察画面、音频、看门狗和最小剩余内存。反复进出游戏 30 次，检查活动分配和文件句柄回归稳态，PSRAM 最大连续块无持续下降。保留每次记录对应的构建提交、板型和屏幕。 |

M0 的首批工作是记录模板启动资源，并采集 LCD、TF、音频和多点触控日志。Retro-Go 的触屏组合键和性能指标以新工程的实板记录验收。
