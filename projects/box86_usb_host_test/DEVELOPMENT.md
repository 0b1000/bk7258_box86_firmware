# BOX86 USB Host 测试工程开发指南

基于 `projects/box86_template` 复制，未修改 `projects/box86_template` 与 `sdk/bk_avdk_smp` 上游源码。

## 关键配置差异（相对 `box86_template`）

* `ap/config/bk7258_ap/config`：
  * `CONFIG_USB_HOST=y`、`# CONFIG_USB_DEVICE is not set`
  * `CONFIG_USB_HUB=y`、`# CONFIG_USB_HUB_MULTIPLE_DEVICES is not set`
  * `CONFIG_USBH_MSC=y`、`# CONFIG_USBD_HID is not set`
  * `CONFIG_LOG_LEVEL=4`（开启 `USB_LOG_DBG` 调试日志）
  * 保持 `CONFIG_USB_VBAT_CONTROL_GPIO_ID=0xff`（`GPIO_28` 为本板 DVP_EN）
  * 保持 `# CONFIG_USB_DMA_ENABLE is not set`（PIO 模式）
* `ap/CMakeLists.txt`：AP 依赖新增 `bk_usb`、`fatfs`、`bk_vfs`。
* `CMakeLists.txt`：工程名改为 `box86_usb_host_test`，移除已不用的 `gpio_dev_unprotect_unmap` 宏兼容。

## 构建、烧录与监视

```sh
cd projects/box86_usb_host_test
make bk7258
make run PORT=/dev/ttyUSB0
make tty PORT=/dev/ttyUSB0
```

## 实测备注

* `MUSB` 的 `0x0A`（`IS`）寄存器为读清中断，诊断监测线程仅读取非破坏性寄存器（`FADDR`、`POWER`、`IE`、`FRAME`、`DEVCTL` 与 `0x700..0x710`）。
* 在已插 U 盘的情况下，`bk_usb_open(USB_HOST_MODE)` 后可正常触发 `USB_IS_CONN` 并协商到 High-Speed (480M)，FatFs `2:`（`DISK_NUMBER_UDISK`）可正常挂载并读取根目录。
