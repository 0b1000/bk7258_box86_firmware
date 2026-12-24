# BOX86 USB Host 测试固件（`box86_usb_host_test`）

基于 `box86_template` 派生的 **BK7258 SMP 86-Box** USB Host / MSC 验证工程，用于验证 U 盘握手枚举、High-Speed 协商、扇区只读检查与 FatFs 根目录读取。

## 文档导航

* **使用说明**：[USAGE.md](USAGE.md)
* **开发说明**：[DEVELOPMENT.md](DEVELOPMENT.md)

## 主要功能

* 开机投票 `PM_CPU_FRQ_480M` 并自动调用 `bk_usb_open(USB_HOST_MODE)`；
* 保持 `CONFIG_USB_VBAT_CONTROL_GPIO_ID=0xff`（避免误触 `GPIO_28` DVP 电源）；
* `usbh_device_mount_done_callback` / `unmount` 打印完整设备与接口信息；
* 后台线程监测非破坏性 MUSB 寄存器（`POWER`、`DEVCTL`、`FADDR`、`FRAME`、`IE` 与 wrapper 寄存器）；
* MSC 就绪后自动执行 sector 0 只读检查（验证 `55 aa` 签名）并挂载 FatFs `2:` 列出前 16 个根目录条目；
* 480×480 LVGL v8 界面实时显示连接状态、VID:PID、速率、容量/FatFs 状态和关键寄存器，支持 **Reopen Host** 与 **Probe MSC**。
