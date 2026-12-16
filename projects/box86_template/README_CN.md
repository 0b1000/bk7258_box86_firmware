# BOX86 模板工程 (`box86_template`)

[English README](README.md)

面向 **BK7258 SMP 86 盒**（`480x480` RGB LCD + `CHSC5xxx` 电容触摸屏 + `GPIO_7` PWM 背光）的精简工程模板，基于 `sdk/bk_avdk_smp` 构建，可直接复制作为新项目起点。

---

## 1. 快速上手（复制创建新项目）

1. 在 `projects/` 下复制模板目录为你的新项目名称：

   ```sh
   cp -r projects/box86_template projects/my_box86_app
   ```

2. 修改 `projects/my_box86_app/CMakeLists.txt` 中的工程名：

   ```cmake
   project(my_box86_app)
   ```

3. 编译、烧录并打开串口监视器验证：

   ```sh
   cd projects/my_box86_app
   make bk7258 run tty   # 或分开执行: make bk7258 && make run && make tty
   ```

4. 开始编写你的业务与界面代码：
   - `ap/app_ui.c` / `ap/app_ui.h`：LVGL v8 界面逻辑（`480x480`）
   - `ap/ap_main.c`：外设初始化、串口 CLI 与后台任务入口

---

## 2. 目录结构

```text
box86_template/
├── CMakeLists.txt                   # 工程名与构建入口
├── Makefile                         # 引用 sdk/bk_avdk_smp 构建系统
├── pj_config.mk                     # 工程级 Make 配置
├── partitions/bk7258/
│   ├── auto_partitions.csv          # Flash 分区表
│   └── ram_regions.csv              # SRAM / PSRAM 分区配置 (16 MiB PSRAM)
├── cp/
│   ├── CMakeLists.txt
│   ├── cp_main.c                    # 启动 CP1/SMP 核
│   └── config/bk7258/               # CP 核 Kconfig 与 GPIO 配置
└── ap/
    ├── CMakeLists.txt               # AP 源码与组件依赖
    ├── ap_main.c                    # 显示/背光/触摸初始化与示例 CLI
    ├── app_ui.c / app_ui.h          # LVGL v8 示例界面（点击计数 + 背光滑条）
    ├── bsp/
    │   ├── lcd_box86.c / .h         # 480x480 RGB666 LCD 时序与设备描述
    │   ├── lcd_backlight.c / .h     # PWM_ID_1 (GPIO_7) 背光驱动
    │   └── tp_chsc5xxx.c / .h       # CHSC5xxx I2C1 电容触摸驱动
    └── config/bk7258_ap/
        ├── config                   # AP 核 Kconfig（默认 LVGL v8，已配好常用外设）
        └── usr_gpio_cfg.h           # 板级引脚复用与 GPIO_PWM_MAP_TABLE
```

---

## 3. 已预置的硬件支持

- **RGB LCD (`480x480`)**：`lcd_device_box86`（`ap/bsp/lcd_box86.c`）
- **PWM 背光**：`GPIO_7` / `PWM_ID_1`（`ap/bsp/lcd_backlight.c`，需保持 `# CONFIG_PWM_USE_DEFAULT_GPIO_MAP is not set`）
- **电容触摸 (`CHSC5xxx`)**：`I2C_ID_1`（`GPIO_0` SCL、`GPIO_1` SDA）、`INT=GPIO_8`、`RST=GPIO_9`（`ap/bsp/tp_chsc5xxx.c`，需保持 `# CONFIG_TP is not set`）
- **其他板载外设**：`ap/config/bk7258_ap/usr_gpio_cfg.h` 与 `config` 已预置 TF 卡（`GPIO_2/3/4`、`SD_CD=GPIO_6`）、音频（`PA_EN=GPIO_5`）、DVP 摄像头（`DVP_EN=GPIO_28`、`RST=GPIO_50`、共用 `I2C_ID_1`）、电池 ADC（`ADC_14`/`GPIO_12`）、Wi-Fi、BLE 及 USB Device 配置，按需在 `ap/CMakeLists.txt` 添加对应 `PRIV_REQUIRES` 即可使用。

> [!NOTE]
> 如果新项目同时使用 DVP 摄像头和 `CHSC5xxx` 触摸，注意 `bk_dvp_close()` 会反初始化共用的 `I2C_ID_1`；关闭摄像头后需重新初始化 `I2C_ID_1`（100 kHz）以恢复触摸，具体写法可参考 `projects/box86_factory_test/ap/factory_test/ft_camera.c`。

---

## 4. 编译、烧录与串口监视

在工程目录下执行全量编译：

```sh
cd projects/box86_template
make bk7258
```

编译生成的合包固件位于：

```text
projects/box86_template/build/bk7258/box86_template/package/all-app.bin
```

直接使用 `make run` 烧录（若尚未编译固件会自动先编译 `bk7258`；多串口时可用 `PORT=/dev/ttyUSBx` 指定端口，或用 `make bk7258 run` 编译后立即烧录）：

```sh
cd projects/box86_template
make run
# 指定串口或编译并烧录：
# make run PORT=/dev/ttyUSB0
# make bk7258 run
```

等价底层 `bk_loader` 命令：

```sh
bk_loader download -i build/bk7258/*/package/all-app.bin -r
```

使用 `make tty` 启动交互式串口监视器（[tools/bk_monitor.py](../../tools/bk_monitor.py)，默认 `115200` 波特率，自动识别唯一可用串口，支持基本复位与串口 CLI 交互）：

```sh
cd projects/box86_template
make tty
# 指定串口/波特率/附加参数，或组合编译烧录后自动打开监视器：
# make tty PORT=/dev/ttyUSB0 BAUD=115200
# make tty MONITOR_FLAGS="--reset"     # 连接时触发一次复位
# make tty MONITOR_FLAGS="-t"          # 启动时默认开启时间戳
# make run tty                         # 烧录后直接进入串口监视器
# make bk7258 run tty                  # 编译 -> 烧录 -> 进入串口监视器
```

监视器快捷键：

- `Ctrl+]`：退出监视器
- `Ctrl+R`：复位开发板（先尝试 RTS 脉冲，再发送串口复位命令）
- `Ctrl+T`：开关时间戳（默认关闭）

串口 CLI 示例（`UART1`，115200 波特率）：

```text
app                 # 打印当前剩余 Heap 与 PSRAM 信息
app bl <0-100>      # 调节 LCD 背光亮度百分比
```
