# BOX86 USB Host 探测工具（`box86_usb_host_probe`）

基于 `box86_template` 派生的 **BK7258 SMP 86-Box** USB Host 探测工具，内置 **Probe / MSC / Gamepad** 三个独立页面，支持热插拔自动跳转与手动标签切换。

## 文档导航

* **使用说明**：[USAGE.md](USAGE.md)
* **开发说明**：[DEVELOPMENT.md](DEVELOPMENT.md)

## 主要功能

* 开机投票 `PM_CPU_FRQ_480M` 并自动打开 `USB_HOST_MODE`（保持 `CONFIG_USB_VBAT_CONTROL_GPIO_ID=0xff`，避免误触 `GPIO_28` DVP 电源）；
* **Probe（探测页）**：连接状态、`VID:PID`、速率、`bcdUSB`、接口与绑定驱动列表、非破坏性 MUSB 寄存器；
* **MSC（U 盘专属页）**：容量与块信息、sector 0 校验（`55 aa`）、FatFs `2:` 挂载状态及可滚动根目录列表（已实测 High-Speed 480M U 盘）；
* **Gamepad（手柄专属页）**：支持 XInput（Xbox 360，含 MS OS 1.0 `"MSFT100"` / `"XUSB10"` 握手锁模式、17 键、双摇杆、双模拟扳机、LED 确认与 Rumble 震动）以及 DInput/Switch HID 报文探测（`20bc:5158` 北通鲲鹏 20 有线已实测 3/3 稳定锁 XInput）。
