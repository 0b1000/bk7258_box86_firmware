# LVGL Widgets v9 工程中文说明（BOX86 主板适配版）

本工程基于原厂 `lvgl/widgets_v9` 示例适配到 BK7258 BOX86 主板，仅保留「480x480 RGB666 屏幕 + PWM 背光 + CHSC5xxx 触摸」最小功能集，运行 LVGL v9 官方 `lv_demo_widgets()` 演示界面。

## 1. 目录结构
```text
widgets_v9/
├── CMakeLists.txt                       # 顶层 CMake 构建入口 (project(widgets_v9))
├── Makefile                             # Make 构建入口 (指向 ../../sdk/bk_avdk_smp)
├── ap/                                  # AP 核业务代码
│   ├── ap_main.c                        # LVGL v9、box86 LCD、PWM 背光、CHSC5xxx 触摸与 demo 初始化
│   ├── bsp/                             # 工程内自包含板级驱动
│   │   ├── lcd_box86.c/.h               # 480x480 RGB666 屏参描述 (lcd_device_box86)
│   │   ├── lcd_backlight.c/.h           # PWM/GPIO 背光驱动
│   │   └── tp_chsc5xxx.c/.h             # CHSC5xxx 触摸驱动 (覆盖弱符号 drv_tp_read)
│   └── config/bk7258_ap/                # 精简版 AP 配置与 usr_gpio_cfg.h
├── cp/                                  # CP 核配置与 usr_gpio_cfg.h (保留 UART0 GPIO_10/11)
└── partitions/                          # 分区与 RAM 区域配置
```

## 2. 硬件适配与精简配置
- **RGB666 屏幕**：使用 `lcd_device_box86`（`480x480`，源格式 `PIXEL_FMT_RGB565`，输出 `PIXEL_FMT_RGB666`），引脚为 `GPIO_14, 16..26, 40..48, 53`。
- **PWM 背光**：`GPIO_7` 通过 `ap/config/bk7258_ap/usr_gpio_cfg.h` 中的 `GPIO_PWM_MAP_TABLE` 映射到 `PWM_ID_1`（开启 `CONFIG_PWM=y`，关闭 `CONFIG_PWM_USE_DEFAULT_GPIO_MAP`）。
- **电容触摸**：使用 `ap/bsp/tp_chsc5xxx.c` 驱动 `CHSC5xxx`，硬件 `I2C_ID_1`（`GPIO_0` SCL, `GPIO_1` SDA），`INT=GPIO_8`，`RST=GPIO_9`。AP 关闭 `CONFIG_TP` 与 `CONFIG_SIM_I2C`，由 `tp_chsc5xxx.c` 强符号覆盖 `lvgl_v9/porting/lv_port_indev.c` 中的 `__attribute__((weak)) drv_tp_read()`。
- **未用引脚安全状态**：AP 侧将 `GPIO_5`（PA_EN）与 `GPIO_28`（DVP_EN）默认设为输出低下拉禁用，防止功放底噪或摄像头误上电；CP 侧移除冲突的 `GPIO_5` 上拉并保留 `UART0`（`GPIO_10/11`）。
- **外设精简**：AP `config` 关闭音频、DVP 摄像头、TF 卡/FatFs/SDIO、SARADC、USB、蓝牙/BLE、Wi-Fi 协议栈及原厂多余 LCD/TP 驱动；CP 侧关闭 `CONFIG_TOUCH`、`CONFIG_TOUCH_TEST`、`CONFIG_SUPPORT_IRDA`、`CONFIG_I2S` 等冲突或多余配置。

## 3. 编译方法
```sh
cd projects/widgets_v9
make bk7258
```

编译输出产物：
- 合包固件：`projects/widgets_v9/build/bk7258/widgets_v9/package/all-app.bin`
- OTA 固件：`projects/widgets_v9/build/bk7258/widgets_v9/package/app_pack.rbl`

## 4. 运行流程
1. `bk_init()` 与 `media_service_init()` 完成基础系统服务与 PSRAM 电源投票初始化。
2. `lvgl_app_widgets_init()` 分配双帧缓冲，通过 `bk_display_rgb_new()` / `bk_display_open()` 打开 `lcd_device_box86`，初始化 `lv_vendor_init()`，调用 `bk_lcd_backlight_init()` / `bk_lcd_backlight_on()` 点亮 `GPIO_7` (`PWM_ID_1`) 背光，调用 `drv_tp_open(480, 480, TP_MIRROR_NONE)` 启动 `CHSC5xxx` 触摸，随后创建 `lv_demo_widgets()` 并启动 `lv_vendor_start()`。
3. 上电后可通过 `UART1` 查看启动日志，并在屏幕上滑动/点击验证 LVGL v9 控件与触摸响应。

## 5. 常见问题
- **屏幕不亮或无显示**：检查 `GPIO_7` (`PWM_ID_1`) 背光映射及 `ap/config/bk7258_ap/usr_gpio_cfg.h` 中的 RGB666 引脚配置。
- **触摸无响应**：确认 `I2C_ID_1`（`GPIO_0/1`）、`INT=GPIO_8`、`RST=GPIO_9` 接线正常，并在 `app.map` 中核对 `drv_tp_read` / `drv_tp_open` 链接自 `tp_chsc5xxx.c.obj`（且 `# CONFIG_TP is not set`）。
