# BOX86 USB Host 测试固件使用指南

## 1. 刷入固件

使用构建产出的完整合包文件：`build/bk7258/box86_usb_host_test/package/all-app.bin`。

```sh
bk_loader download -i all-app.bin -r -p /dev/ttyUSB0
```

## 2. 界面操作

* 顶部状态徽章显示当前连接状态（等待 / 已连接 / 已断开）。
* 中间卡片展示 `VID:PID`、速率（LS/FS/HS）、MSC 容量/FatFs 探测结果及 MUSB 寄存器状态。
* 底部按钮：**Reopen Host**（重新打开 Host 模式）、**Probe MSC**（手动重新读取 sector 0 与 FatFs `2:`）。

## 3. 串口 CLI（115200 波特率）

```text
ap_cmd app status       # 打印 MUSB 寄存器与挂载状态
ap_cmd app lsusb        # 打印 USB 拓扑与完整描述符
ap_cmd app msc          # 只读检查 sector 0 并挂载 FatFs 2: 列出根目录
ap_cmd app open         # 打开 USB Host
ap_cmd app close        # 关闭 USB Host
ap_cmd app reopen       # 重新打开 USB Host
ap_cmd app bl <0-100>   # 调整背光亮度
```
