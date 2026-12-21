# BOX86 Retro-Go 开发指南

本文档面向开发者与 AI Agent，用于快速理解工程边界、构建烧录、补丁流程与核心性能架构。

## 1. 硬性约束

1. **禁止直接修改上游子模块**：`sdk/bk_avdk_smp` 与 `third_party/retro-go` 必须保持干净。
2. **所有 Retro-Go 上游改动必须落在 [patches/bk7258.patch](patches/bk7258.patch)**：`build/retro-go-source` 是 `Makefile` 根据 `third_party/retro-go` 当前提交 + `patches/bk7258.patch` 自动生成的构建目录（带 SHA-256 stamp），直接修改它而不更新补丁会在下次变更时被覆盖。
3. **提交范围**：仅暂存本工程相关改动，勿误提交仓库根目录的无关未跟踪目录。

## 2. 环境准备与常用命令

依赖工具：Beken 工具链、Python 依赖、Ninja，以及 `git`、`tar`、`patch`、`sha256sum`。

```sh
# 1) 在仓库根目录同步子模块
git submodule update --init --recursive

# 2) 进入工程目录
cd projects/box86_retro_go

# 3) 仅准备打过补丁的 Retro-Go 源码（可选）
make apply-patch

# 4) 修改 build/retro-go-source 后重新生成 patches/bk7258.patch
make update-patch

# 5) 编译完整固件（输出 build/bk7258/box86_retro_go/package/all-app.bin）
make bk7258

# 6) 烧录到开发板并重启
make run PORT=/dev/ttyUSB0

# 7) 打开串口监视器（默认 115200）
make tty PORT=/dev/ttyUSB0
```

也可以链式执行增量编译与烧录：`make -C projects/box86_retro_go bk7258 run PORT=/dev/ttyUSB0`。

## 3. 目录与模块索引

```text
projects/box86_retro_go/
├── Makefile                        # 调用 tools/retro_go_patch.py 准备源码并调起 SDK 构建
├── tools/
│   └── retro_go_patch.py           # 解压 third_party/retro-go、应用/重新生成 bk7258.patch
├── ap/
│   ├── CMakeLists.txt              # 注册源码与编译等级（默认 -O2；显示/输入/模拟器核心为 -O3）
│   ├── ap_main.c                   # AP 入口、480 MHz CPU1 投票、retro-go 任务及 `ap_cmd retro`
│   ├── bsp/                        # 屏幕 (lcd_box86)、背光 (PWM)、触控 (box86_touch / CHSC5xxx)
│   └── retro_go_port/
│       ├── box86_config.h          # 480×480 屏幕与可视区宏 (RG_SCREEN_VISIBLE_AREA = {.bottom=140})
│       ├── box86_display.{c,h}     # 四缓冲零拷贝 RGB 显示、DMA2D 清边/叠加/异步条带搬运
│       ├── box86_display_driver.h  # Retro-Go lcd_* 内联桥接
│       ├── box86_audio.c           # 32 kHz 单声道 audio_play 驱动（frame_size = sample_rate/100）
│       ├── box86_storage.{c,h}     # FATFS /sd 挂载与包装
│       ├── box86_save.{c,h}        # 即时存档适配
│       ├── box86_runtime.{c,h}     # 启动切换与运行期请求管理
│       └── input/                  # 底部 140px 触控键位、D-pad/Joystick 绘制与 Perf stats 徽标
├── partitions/bk7258/
│   ├── auto_partitions.csv         # Flash 分区表
│   └── ram_regions.csv             # SRAM/PSRAM 布局
└── patches/bk7258.patch            # 对 third_party/retro-go (4ced120) 的完整补丁
```

## 4. 修改 Retro-Go 上游代码的补丁流程

修改 `build/retro-go-source/` 后，直接运行：

```sh
cd projects/box86_retro_go
make update-patch
```

该命令会调用 [tools/retro_go_patch.py](tools/retro_go_patch.py) 从 `third_party/retro-go` 干净归档导出上游代码并与 `build/retro-go-source/` 对比（忽略 `.box86-stamp-*`），重新生成 [patches/bk7258.patch](patches/bk7258.patch)。

生成后用 `git diff --stat projects/box86_retro_go/patches/bk7258.patch` 确认仅包含预期文件且头为 `a/...` / `b/...`。

## 5. 显示、内存与性能关键点

* **MPU 缓存属性**（见 `sdk/bk_avdk_smp/ap/middleware/soc/bk7258_ap/mpu_cfg.c`）：
  * SRAM（`0x28000000`）：Write-Through 缓存，DMA2D 直接读取无需额外 clean。
  * PSRAM（`0x60000000`）：**non-cacheable**。CPU 逐字写 PSRAM 帧缓冲会阻塞总线，因此 `rg_display.c` 已改为 `BOX86_BLIT_STRIP_LINES = 16` 的双缓冲 SRAM 条带 + `box86_display_blit_strip_async()` 硬件 DMA2D 异步搬运。
* **滤波与混合优化**（`rg_display.c` 中 `#ifdef RG_TARGET_BOX86`）：
  * `blend_pixels_le()` 去除了冗余的 `if (a == b)` 分支；
  * `filter_y` 使用 4 字节对齐的 32-bit SWAR 双像素并行混合 `blend_pixels_le_pair()` 直接写入条带缓冲；
  * `update_viewport_scaling()` 预计算 `filter_x_indices[]`，`RG_PIXEL_PAL565_LE` 且无连续 3 像素重复时走单遍融合 `filter_x`。
* **音频节拍**：
  * `box86_audio.c` 使用 `frame_size = ((sample_rate / 100 + 1) & ~1) * sizeof(int16_t)` 与 `pool_size = config.frame_size * 6`。
* **多核与任务**：BK7258 AP 为 `CONFIG_CPU_CNT = 2`（FreeRTOS SMP）。`retro-go` 栈 12 KiB，`rg_display` 栈 4 KiB（静态分配在 SRAM），`retro_lcd` worker 栈 2 KiB（优先级 `configMAX_PRIORITIES - 1 - 2`）。
* **Flash 分区要点**（[partitions/bk7258/auto_partitions.csv](partitions/bk7258/auto_partitions.csv)）：
  * `primary_bootloader` 68K、`primary_cp_app` 1292K、`primary_ap_app` 1496K、`usr_config` 60K @ `0x3EB000`、`ota` 3584K @ `0x400000`。

## 6. 串口诊断与排查

默认波特率 `115200`，在 CP 串口通过 `ap_cmd` 转发到 AP：

```text
ap_cmd retro
```

输出示例：

```text
heap=58192 sc=2 flt=0 rg=397 (7898us/f) | dc=8846 df=48 dma=379us/op
```

* `heap`：AP 剩余 SRAM 堆字节数
* `sc` / `flt`：当前缩放模式 / 滤波模式（`0=Off, 1=Horiz, 2=Vert, 3=Both`）
* `rg` / `us/f`：`write_update()` 累计帧数与开机平均微秒数（测瞬时帧耗时请在游戏稳态下间隔 2 秒采样两次做差分）
* `dc` / `df` / `dma`：DMA2D copy 次数、fill 次数、单次平均耗时

周期日志格式：

```text
[debug] STACK:9192, HEAP:56+7961 (0+0), BUSY:50%, FPS:60 (S:0 R:0+60), BATT:0
```

其中 `FPS` 为模拟主循环速率，`S` 为跳过渲染帧数，`R:0+60` 为实际渲染帧数。

定位符号地址或汇编时可直接检查：

* `build/bk7258/box86_retro_go/bk7258_ap/app.map`
* `arm-none-eabi-objdump -d -S build/bk7258/box86_retro_go/bk7258_ap/armino/ap/CMakeFiles/__armino_ap.dir/__/build/retro-go-source/components/retro-go/rg_display.c.obj`

## 7. 变更验证清单

* 修改 Retro-Go 上游源码后已重新生成 [patches/bk7258.patch](patches/bk7258.patch)，确认 `third_party/retro-go` 与 `sdk/bk_avdk_smp` 无脏改动。
* `make -C projects/box86_retro_go bk7258` 编译通过，无新增严重告警。
* 如改动涉及显示/输入/音频/存储，已烧录（`make run PORT=/dev/ttyUSB0`）并通过串口确认 `[debug]` FPS、`ap_cmd retro` 与 `heap` 正常。
