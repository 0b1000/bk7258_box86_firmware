# BOX86 启动模板（`box86_template`）

`box86_template` 是面向 **BK7258 SMP 86-Box** 开发板的干净可复制工程模板，基于 `sdk/bk_avdk_smp` 构建，预置了 `480×480` RGB LCD、`CHSC5xxx` 电容触控、`GPIO_7` PWM 背光与常用外设配置。

## 文档导航

* **普通用户**：请阅读 [USAGE.md](USAGE.md)（刷入模板示例固件、基础界面体验与串口交互）。
* **开发者 / AI Agent**：请阅读 [DEVELOPMENT.md](DEVELOPMENT.md)（复制模板新建工程、目录结构、硬件引脚配置、构建烧录与串口监视快捷键）。

## 预置能力

* **显示与触控**：`480×480` RGB666 LCD（`lcd_device_box86`）、`PWM_ID_1`（`GPIO_7`）背光控制与 `I2C_ID_1` 上的 `CHSC5xxx` 电容触控。
* **示例界面**：内置 LVGL v8 启动界面（计数按钮与背光亮度滑条），用于快速验证显示与触控。
* **外设就绪**：`ap/config/bk7258_ap/config` 与 `usr_gpio_cfg.h` 已预配 SDIO TF 卡、音频功放、DVP 摄像头、电池 ADC、Wi-Fi、BLE 与 USB Device。
