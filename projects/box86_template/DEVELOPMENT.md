# BOX86 启动模板开发指南

本文档面向开发者与 AI Agent，说明如何基于 `box86_template` 快速派生新工程、了解硬件引脚与目录结构、以及完成构建烧录和串口调试。

## 1. 基于模板新建工程

```sh
# 1) 复制模板目录
cp -r projects/box86_template projects/my_box86_app

# 2) 修改 projects/my_box86_app/CMakeLists.txt 中的工程名
#    project(my_box86_app)

# 3) 编译、烧录并打开串口监视器
cd projects/my_box86_app
make bk7258 run tty
```

业务代码入口：

* `ap/app_ui.c` / `ap/app_ui.h`：LVGL v8 UI（`480×480`）
* `ap/ap_main.c`：外设初始化、CLI 命令与后台任务

## 2. 目录结构

```text
box86_template/
├── CMakeLists.txt                   # 工程名与构建入口
├── Makefile                         # 对接 sdk/bk_avdk_smp 构建系统
├── pj_config.mk                     # 工程级 Make 覆盖配置
├── partitions/bk7258/
│   ├── auto_partitions.csv          # Flash 分区布局
│   └── ram_regions.csv              # SRAM / PSRAM 布局（16 MiB PSRAM）
├── cp/
│   ├── CMakeLists.txt
│   ├── cp_main.c                    # 启动 CP1/SMP 核心
│   └── config/bk7258/               # CP Kconfig 与 GPIO 配置
└── ap/
    ├── CMakeLists.txt               # AP 源码与组件依赖
    ├── ap_main.c                    # 显示/触控启动与 CLI 入口
    ├── app_ui.c / app_ui.h          # LVGL v8 示例界面
    ├── bsp/
    │   ├── lcd_box86.c / .h         # 480×480 RGB666 LCD 时序与设备描述
    │   ├── lcd_backlight.c / .h     # PWM_ID_1 (GPIO_7) 背光驱动
    │   └── tp_chsc5xxx.c / .h       # CHSC5xxx I2C1 电容触控驱动
    └── config/bk7258_ap/
        ├── config                   # AP Kconfig（LVGL v8、Wi-Fi/BLE/DVP/Audio/FatFs/USB）
        └── usr_gpio_cfg.h           # 板级 pinmux 与 GPIO_PWM_MAP_TABLE
```

## 3. 预配硬件资源

* **RGB LCD（`480×480`）**：`lcd_device_box86`（`ap/bsp/lcd_box86.c`）
* **PWM 背光**：`GPIO_7` / `PWM_ID_1`（`ap/bsp/lcd_backlight.c`，需保持 `# CONFIG_PWM_USE_DEFAULT_GPIO_MAP is not set`）
* **电容触控（`CHSC5xxx`）**：`I2C_ID_1`（`GPIO_0` SCL、`GPIO_1` SDA）、`INT=GPIO_8`、`RST=GPIO_9`（`ap/bsp/tp_chsc5xxx.c`，需保持 `# CONFIG_TP is not set`）
* **其他外设**：`SDIO TF`（`GPIO_2/3/4`，`SD_CD=GPIO_6`）、`Audio`（`PA_EN=GPIO_5`）、`DVP Camera`（`DVP_EN=GPIO_28`，`RST=GPIO_50`，复用 `I2C_ID_1`）、`Battery ADC`（`ADC_14`/`GPIO_12`）、Wi-Fi、BLE 与 USB Device 均已在 `usr_gpio_cfg.h` 与 `config` 中预配。

> 提示：同时使用 DVP 摄像头与 `CHSC5xxx` 触控时，`bk_dvp_close()` 会反初始化复用的 `I2C_ID_1`；关闭摄像头后请重新初始化 `I2C_ID_1`（100 kHz）以保持触控可用（可参考 `projects/box86_factory_test/ap/factory_test/ft_camera.c`）。

## 4. 构建、烧录与串口监视

```sh
cd projects/box86_template

# 仅编译（输出 build/bk7258/box86_template/package/all-app.bin）
make bk7258

# 烧录（缺固件时会自动先编译；支持 PORT=/dev/ttyUSB0）
make run PORT=/dev/ttyUSB0

# 打开串口监视器（默认 115200，自动探测串口）
make tty PORT=/dev/ttyUSB0
# 可选：make tty MONITOR_FLAGS="--reset" 或 "-t"（启动显示时间戳）
# 组合命令：make bk7258 run tty
```

串口监视器（[tools/bk_monitor.py](../../tools/bk_monitor.py)）快捷键：

* `Ctrl+]`：退出
* `Ctrl+R`：复位目标板（RTS 脉冲 + 串口重启指令）
* `Ctrl+T`：切换时间戳

CLI 示例（`UART1`，`115200` 波特率）：

```text
app                 # 打印可用堆与 PSRAM 信息
app bl <0-100>      # 调整 LCD 背光亮度
```
