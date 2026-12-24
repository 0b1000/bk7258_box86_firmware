# BOX86 USB Host 探测工具开发指南

基于 `projects/box86_template` 复制，未修改 `projects/box86_template` 与 `sdk/bk_avdk_smp` 上游源码。

## 目录结构（AP 核心模块）

* `ap/ap_main.c`：USB Host 自动启动、MUSB 非破坏性寄存器监测、MSC/FatFs 探测、热插拔自动跳转与 CLI。
* `ap/usb_gamepad.{c,h}`：XInput（`ff/5d/01`，含 MS OS 1.0 握手与 20B 粘包循环解析）与通用 HID/Switch（`03/xx/xx`）驱动，另含安全版 `usb_gamepad_dump_tree()` 与 Bulk-OUT workaround（绕开 SDK `musb_intr_pipe_init()` 的 FIFO 索引 bug）。
* `ap/app_ui.{c,h}`：顶部导航栏、状态徽章、三页容器调度与 33 ms 定时刷新。
* `ap/ui/ui_probe.c`、`ap/ui/ui_msc.c`、`ap/ui/ui_gamepad.c`、`ap/ui/ui_internal.h`：三个独立页面模块与共享 helper。

## 关键配置差异（相对 `box86_template`）

* `ap/config/bk7258_ap/config`：
  * `CONFIG_USB_HOST=y`、`# CONFIG_USB_DEVICE is not set`
  * `CONFIG_USB_HUB=y`、`# CONFIG_USB_HUB_MULTIPLE_DEVICES is not set`
  * `CONFIG_USBH_MSC=y`、`# CONFIG_USBD_HID is not set`
  * `CONFIG_LOG_LEVEL=4`（开启 `USB_LOG_DBG` 调试日志）
  * 保持 `CONFIG_USB_VBAT_CONTROL_GPIO_ID=0xff`（`GPIO_28` 为本板 DVP_EN）
  * 保持 `# CONFIG_USB_DMA_ENABLE is not set`（PIO 模式）
* `ap/CMakeLists.txt`：AP 依赖新增 `bk_usb`、`fatfs`、`bk_vfs`，include 新增 `./ui`。
* `CMakeLists.txt`：工程名改为 `box86_usb_host_probe`。

## 构建、烧录与监视

```sh
cd projects/box86_usb_host_probe
make bk7258
make run PORT=/dev/ttyUSB0
make tty PORT=/dev/ttyUSB0
```
