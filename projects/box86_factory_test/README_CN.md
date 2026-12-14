# BOX86 产测工程 (`box86_factory_test`)

基于 BEKEN ARMINO (`bk_avdk_smp`) 平台开发的 BK7258 SMP 86 盒（`480x480` RGB LCD + 电容触摸屏）工厂产测固件。

工程内置 **480x480 LVGL v8 图形产测界面**、**一键自动化自检调度 (`Auto Check`)** 与 **串口命令行工具 (`ft ...`)**，覆盖 9 大核心硬件子系统。

---

## 1. 硬件资源与引脚映射

| 产测项 | 驱动 / 配置 | 引脚与外设映射 | 说明 |
|---|---|---|---|
| **LCD & 背光** | `lcd_device_box86` (`480x480`) | RGB 接口 + PWM 背光 `GPIO_7` (`PWM_ID_1`) | 工程内 `ap/bsp/` 自包含实现 |
| **电容触摸** | `CHSC5xxx` (`ap/bsp/tp_chsc5xxx.c`) | `I2C_ID_1`（`GPIO_0` SCL, `GPIO_1` SDA），`INT=GPIO_8`, `RST=GPIO_9` | 与 DVP 摄像头共用 `I2C1`（`CONFIG_TP=n`） |
| **TF / SD 卡** | FatFs (`1:`) + SDIO Host | `SD_CD=GPIO_6`（低电平有效，内部上拉） | 写入/回读/校验 64 KB (`1:/ft_sd_test.bin`) |
| **音频** | 板载喇叭 & 麦克风 | `PA_EN=GPIO_5`，16 kHz / 16-bit 单声道差分 | 支持 1 kHz 正弦波、2 s PSRAM 录音与回放 |
| **DVP 摄像头** | `bk_camera` / `bk_dvp` | `DVP_EN=GPIO_28`, `RST=GPIO_50`, `XCLK=GPIO_27`, `PCLK=GPIO_29`, `HSYNC=GPIO_30`, `VSYNC=GPIO_31`, `D0..D7=GPIO_32..39`, `I2C_ID_1` (`GPIO_0/1`) | 支持 GC0308 / GC0328C / GC2145 / HM1055 / OV2640 / SC101 |
| **电池与充电** | SARADC + GPIO | `ADC_14`（`GPIO_12`，外部分压 `1:1` -> `2x` 换算 `VBAT`），`BAT_STBY=GPIO_54`, `BAT_CHRG=GPIO_55` | 有效电压范围 2000–5000 mV |
| **Wi-Fi** | `bk_wifi` | STA 扫描 (`bk_wifi_scan_start`) | 输出 STA MAC、总 AP 数、Top 5 AP |
| **BLE** | `bk_bluetooth` / GAP BLE | 扩展主动扫描 (`bk_ble_gap_start_scan`) | 输出 BLE MAC、设备数、最强设备信息 |
| **USB HID** | CherryUSB HID Mouse | `USB_DEVICE_MODE`，VID `0xFFFF`，PID `0x7258`，无 GPIO 冲突描述符 | 控制主机光标顺时针画约 80 px 正方形并返回原点 |

> [!CAUTION]
> **USB1 与 UART0 跨主机连接警告：**
> **禁止将 `USB1` 与 `UART0` 同时连接到不同的主机（`Do not connect USB1 & UART0 across diff hosts`）。** 跨主机连接可能引起地环路或总线倒灌风险；请连接至同一台主机或使用隔离器。

> [!WARNING]
> **摄像头与触摸共用 I2C1 注意事项：**
> 触摸芯片 `CHSC5xxx` 与 DVP 摄像头共用 `I2C_ID_1`（`GPIO_0` / `GPIO_1`）。打开或关闭摄像头瞬间请避免触摸屏幕。点击 `Back` 离开 Camera 子页面时，UI 会自动调用 `ft_camera_stop()` 释放摄像头、关闭 `GPIO_28` 供电并重新初始化 `I2C_ID_1` 以恢复触摸功能。

---

## 2. 9 项 LVGL v8 产测界面功能说明 (`480x480`)

- **线程安全刷新机制**：所有后台任务或异步回调仅调用 `ft_ui_notify_update(item)` 在临界区中置位 `dirty_mask`，不直接调用任何 LVGL API；由 LVGL 渲染线程中的 `100 ms` `lv_timer` 统一刷新主览和当前子页面。
- **主览 Dashboard**：
  - **顶部状态栏 (48 px)**：显示 `BOX86 Factory Test`、总体统计 `PASS x/9 | FAIL y` 与实时 `VBAT` 电压。
  - **中部 3x3 九宫格大卡片**：按 `WAIT` / `RUN` / `PASS` / `FAIL` 动态着色，点击进入对应子测试页。
  - **底部操作栏 (56 px)**：`Auto Check`（触发自动化自检）与 `Reset All`（重置 9 项结果并复位触摸象限统计）。
- **9 个独立子测试页面**（顶部均含 `Back` 按钮与状态徽标，底部固定 `FAIL` / `PASS` 手动复核按钮）：
  1. **LCD & BL**：全屏纯色/彩条图样测试（点击全屏画布循环切换 `Colorbar -> Red -> Green -> Blue -> White -> Black` 并返回子页）；PWM 背光滑条限制在 `5%..100%`（防止 0% 盲操作）；`Off 2s` 按钮先关闭背光并在 2 秒后通过 `lv_timer` 自动恢复原亮度。
  2. **Touch**：4 象限靶点框 + 实时轨迹画布，显示 `(x, y)` 坐标、`Pressed` 状态、`4/4 Zones` 进度及 `Clear` 清空按钮。
  3. **TF Card**：`Run TF Test` 按钮，显示 `SD_CD` (`GPIO_6`) 插拔状态、总容量/可用 MB、读写 KB/s 与校验详情。
  4. **Audio**：`Play 1kHz`、`Record 2s`、`Playback`、`Auto Loop`、`Stop` 按钮与 `0%..100%` 喇叭音量滑条（支持播放中实时调节 DAC 增益），显示音频状态、`peak_amp`、`rms_amp` 与 `recorded_bytes`。
  5. **Camera**：`Start` / `Stop` / `Mirror` 按钮（默认 `Mirror: OFF` 不翻转，点击可切换左右镜像），在 `psram_malloc` 分配的 `320x240` RGB565 `lv_img_dsc_t` 上刷新预览画面，显示传感器名称、分辨率、帧数与 FPS；页面内提示共用 I2C1 注意事项；点 `Back` 离开自动调用 `ft_camera_stop()` 释放摄像头与 `GPIO_28`。
  6. **Battery**：`Sample` 按钮 + 页内 1 秒自动刷新，显示 `ADC_14` 原始值、引脚 mV、`2x` VBAT mV、`BAT_STBY` (`GPIO_54`)、`BAT_CHRG` (`GPIO_55`) 与充电状态。
  7. **Wi-Fi**：`Scan Wi-Fi` 按钮，显示 STA MAC、总 AP 数与 Top 5 AP（SSID / RSSI / CH）。
  8. **BLE**：`Scan BLE` / `Stop` 按钮，显示 BLE MAC、发现设备数及信号最强设备的地址/名称/RSSI。
  9. **USB / Info**：`Init USB` / `Send HID (Move)` 按钮（控制主机光标画约 80 px 小正方形并递增 `HID TX` 计数）、醒目防跨主机提示条，并展示 USB 枚举状态、Free/Min Heap、Free/Total PSRAM、Uptime、固件版本与 Wi-Fi/BLE MAC。

---

## 3. 自动化调度 (`Auto Check`)

点击主览 `Auto Check` 或执行串口命令 `ft run all` 后，`ft_auto_check_run()` 在后台线程按顺序执行 8 项自动化硬件检测：

1. `LCD & BL`（`ft_display_run_lcd_check`）：校验显示句柄并测试 PWM 背光 50% 切换与恢复。
2. `Battery`（`ft_power_run_test`）：采样 `ADC_14` 并检查 VBAT 范围及充电状态引脚。
3. `TF Card`（`ft_sdcard_run_test`）：检测 `SD_CD`、挂载 FatFs 并完成 64 KB 读写校验。
4. `Audio`（`ft_audio_run_loopback_test`）：并发播放 1.2 s `1 kHz` 音调并同步麦克风录音，校验采样 `peak`、`rms` 及 `1 kHz` 频点能量占比。
5. `Camera`（`ft_camera_start` -> 首帧 -> `ft_camera_stop`）：探测 DVP 传感器并等待首帧（最长 `3 s` 超时），随后关闭摄像头电源并恢复共用 `I2C1`。
6. `Wi-Fi`（`ft_wifi_start_scan`）：启动扫描并轮询等待完成（最长 `10 s` 超时）。
7. `BLE`（`ft_ble_start_scan(3000)`）：启动 3 s BLE 扫描并轮询等待结束（最长 `6 s` 超时）。
8. `USB / Info`（`ft_usb_run_test`）：检查 USB 枚举状态并发送零位移 HID 测试报告。

`Touch` 为 4 象限人机交互项，需在 Touch 子页面完成点击验证。

---

## 4. 串口 `ft` 命令用法

默认调试/CLI 打印端口为 `UART1`（`CONFIG_UART_PRINT_PORT=1`）。

```text
ft status                          # 查看全部 9 项状态与系统/内存/MAC/USB 信息
ft run <item|all>                  # 运行指定项 (lcd/touch/sd/audio/cam/bat/wifi/ble/usb/all)
ft bl <0-100|on|off>               # 设置 LCD 背光亮度
ft sd                              # 执行 TF 卡读写校验测试
ft audio [tone|rec|play|stop|loop|vol <0-100>] # 执行音频测试或调节喇叭音量 (0..100%)
ft cam <start|stop|mirror [on|off]> # 启动/停止 DVP 摄像头或切换左右镜像
ft bat                             # 采样 VBAT ADC_14 与充电状态 GPIO
ft wifi                            # 触发 Wi-Fi 扫描
ft ble [stop|ms]                   # 启动 BLE 扫描 (默认 3000ms) 或停止扫描
ft usb                             # 检查 USB 枚举并发送 HID 测试报告
ft pass <item> [msg]               # 手动标记某项为 PASS
ft fail <item> [msg]               # 手动标记某项为 FAIL
ft reset                           # 重置全部产测项为 WAIT
```

---

## 5. 编译与烧录说明

在 `projects/box86_factory_test` 目录下执行全量编译：

```sh
cd projects/box86_factory_test
make bk7258
```

编译生成的合包固件位于：

```text
projects/box86_factory_test/build/bk7258/box86_factory_test/package/all-app.bin
```

直接使用 `make run` 烧录（若固件不存在会自动先编译 `bk7258`；可用 `make bk7258 run` 编译并立即烧录，或加 `PORT=/dev/ttyUSBx` 指定串口）：

```sh
cd projects/box86_factory_test
make run
# 或: make bk7258 run
# 或: bk_loader download -i build/bk7258/*/package/all-app.bin -r
```
