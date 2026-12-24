# BOX86 USB Host 探测工具使用指南

## 1. 刷入固件

使用构建产出的完整合包文件：`build/bk7258/box86_usb_host_probe/package/all-app.bin`。

```sh
bk_loader download -i all-app.bin -r -p /dev/ttyUSB0
```

## 2. 页面与操作

顶部提供 **`Probe` | `MSC` | `Gamepad`** 三个标签页与实时状态徽章（`Waiting` / `U-Disk` / `XInput` / `HID` / `Unbound`），接入设备时会自动跳转对应页面，也可随时手动切换。

* **Probe**：查看设备描述符、接口与驱动绑定情况、MUSB 寄存器，支持 **Reopen Host**。
* **MSC**：查看 U 盘容量、sector 0 签名校验、FatFs `2:` 状态与根目录文件列表，支持 **Re-probe MSC**。
* **Gamepad**：实时查看双摇杆圆盘与坐标、LT/RT 模拟扳机条、17 键按下/已测状态（`X / 17`）、原始报文预览，支持 **Reset** 与 **Rumble**（XInput 模式）。

## 3. 串口 CLI（115200 波特率）

```text
ap_cmd app status                  # 打印 MUSB 寄存器与挂载状态
ap_cmd app lsusb                   # 安全打印 USB 拓扑、接口与端点
ap_cmd app msc                     # 只读检查 sector 0 并挂载 FatFs 2: 列出根目录
ap_cmd app msos                    # 执行字符串描述符与 MS OS 1.0 探测
ap_cmd app page <probe|msc|gp>     # 切换当前 UI 页面
ap_cmd app reset                   # 清零手柄已测按键记录
ap_cmd app rumble                  # 触发一次震动（XInput 模式）
ap_cmd app open|close|reopen       # 控制 USB Host 开关
ap_cmd app bl <0-100>              # 调整背光亮度
```
