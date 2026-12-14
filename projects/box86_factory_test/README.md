# BOX86 Factory Test (`box86_factory_test`)

Production and hardware bring-up test firmware for the BK7258 SMP 86-Box board (`480x480` RGB LCD + capacitive touch), built on BEKEN ARMINO (`bk_avdk_smp`).

It provides an interactive **480x480 LVGL v8 UI**, an **automated self-check scheduler (`Auto Check`)**, and a **serial CLI (`ft ...`)** covering 9 hardware subsystems.

---

## 1. Hardware Resource & Pin Mapping

| Subsystem | Driver / Config | Pin / Interface Mapping | Notes |
|---|---|---|---|
| **RGB LCD** | `lcd_device_box86` (`480x480`) | RGB interface + PWM Backlight `GPIO_7` (`PWM_ID_1`) | Self-contained in `ap/bsp/` |
| **Touch Panel** | `CHSC5xxx` (`ap/bsp/tp_chsc5xxx.c`) | `I2C_ID_1` (`GPIO_0` SCL, `GPIO_1` SDA), `INT=GPIO_8`, `RST=GPIO_9` | Shares `I2C1` with DVP camera (`CONFIG_TP=n`) |
| **TF / SD Card** | FatFs (`1:`) + SDIO Host | `SD_CD=GPIO_6` (active LOW, internal pull-up) | 64 KB write/read/verify test (`1:/ft_sd_test.bin`) |
| **Audio** | Onboard Speaker & Mic | `PA_EN=GPIO_5`, 16 kHz / 16-bit mono differential | 1 kHz sine tone, 2 s PSRAM record & playback |
| **DVP Camera** | `bk_camera` / `bk_dvp` | `DVP_EN=GPIO_28`, `RST=GPIO_50`, `XCLK=GPIO_27`, `PCLK=GPIO_29`, `HSYNC=GPIO_30`, `VSYNC=GPIO_31`, `D0..D7=GPIO_32..39`, `I2C_ID_1` (`GPIO_0/1`) | Supports GC0308 / GC0328C / GC2145 / HM1055 / OV2640 / SC101 |
| **Battery / Charger** | SARADC + GPIO | `VBAT` divider on `ADC_14` (`GPIO_12`, 1:1 divider -> `2x`), `BAT_STBY=GPIO_54`, `BAT_CHRG=GPIO_55` | Valid range 2000–5000 mV |
| **Wi-Fi** | `bk_wifi` | Station scan (`bk_wifi_scan_start`) | Reports STA MAC, AP count, Top 5 APs |
| **BLE** | `bk_bluetooth` / GAP BLE | Extended active scan (`bk_ble_gap_start_scan`) | Reports BLE MAC, device count, strongest device |
| **USB Device** | CherryUSB HID Mouse | `USB_DEVICE_MODE`, VID `0xFFFF`, PID `0x7258`, GPIO-free descriptor | Moves host cursor in a visible ~80 px square and returns to origin |

> [!CAUTION]
> **USB1 & UART0 Host Isolation Warning:**
> **Do not connect USB1 and UART0 across different hosts.** Connecting USB1 and UART0 to two separate PCs/hosts at the same time can cause ground loops or cross-host bus back-powering. Always connect them to the same host or use proper galvanic isolation.

> [!WARNING]
> **Camera & Touch Shared I2C1 Coexistence:**
> `CHSC5xxx` touch and the DVP camera share `I2C_ID_1` (`GPIO_0` / `GPIO_1`). Avoid touching the screen at the moment of starting or stopping the camera. Leaving the Camera page via `Back` automatically calls `ft_camera_stop()`, powers down `GPIO_28`, and re-initializes `I2C_ID_1` to restore touch.

---

## 2. LVGL v8 Factory Test UI (`480x480`)

- **Thread-safe architecture**: Background threads and async callbacks only call `ft_ui_notify_update(item)`, which sets bits in a critical-section-protected `dirty_mask`. A `100 ms` `lv_timer` in the LVGL rendering thread refreshes the dashboard and active subpage.
- **Dashboard**:
  - **Top Bar (48 px)**: `BOX86 Factory Test`, live `PASS x/9 | FAIL y`, and live `VBAT` voltage.
  - **3x3 Grid**: 9 large touch cards color-coded by `WAIT` / `RUN` / `PASS` / `FAIL`.
  - **Bottom Bar (56 px)**: `Auto Check` (runs automated checks) and `Reset All` (resets all 9 results and touch quadrant tracking).
- **9 Sub-Test Pages** (each with `Back` header and fixed manual `FAIL` / `PASS` buttons at the bottom):
  1. **LCD & BL**: Fullscreen pattern overlay (tap to cycle `Colorbar -> Red -> Green -> Blue -> White -> Black -> Exit`), PWM backlight slider (`5%..100%` to prevent blind screen), and `Off 2s` button (sets 0% then auto-restores after 2 s via `lv_timer`).
  2. **Touch**: 4-quadrant target pad (`460x260` aligned around `(240, 240)`), real-time trajectory canvas drawing, `(x, y)` coordinates, `Pressed` state, `4/4 Zones` progress, and `Clear` button.
  3. **TF Card**: `Run TF Test` button, `SD_CD` (`GPIO_6`) status, total/free MB, write/read KB/s, and verification details.
  4. **Audio**: `Play 1kHz`, `Record 2s`, `Playback`, `Auto Loop`, `Stop` buttons, speaker volume slider (`0%..100%`, live DAC gain adjustment), state, `peak_amp`, `rms_amp`, and `recorded_bytes`.
  5. **Camera**: `Start` / `Stop` / `Mirror` buttons (`Mirror: OFF` by default, tap to toggle horizontal mirror), `320x240` RGB565 preview (`psram_malloc` buffer + `lv_img_dsc_t`), sensor name, resolution, frame count, FPS, shared-I2C1 warning, and automatic `ft_camera_stop()` on `Back`.
  6. **Battery**: `Sample` button + 1 s in-page auto-refresh; displays `ADC_14` raw, pin mV, `2x` VBAT mV, `BAT_STBY` (`GPIO_54`), `BAT_CHRG` (`GPIO_55`), and charge status.
  7. **Wi-Fi**: `Scan Wi-Fi` button; displays STA MAC, total AP count, and Top 5 APs (SSID, RSSI, channel).
  8. **BLE**: `Scan BLE` / `Stop` buttons; displays BLE MAC, discovered device count, and strongest device address/name/RSSI.
  9. **USB / Info**: `Init USB` / `Send HID (Move)` buttons (moves host cursor in a visible ~80 px square and increments `HID TX` counter), cross-host `USB1`/`UART0` warning banner, USB enumeration state, Free/Min Heap, Free/Total PSRAM, uptime, FW version, and Wi-Fi/BLE MACs.

---

## 3. Automated Self-Check (`Auto Check`)

Invoked from the dashboard `Auto Check` button or CLI `ft run all`, `ft_auto_check_run()` sequentially tests 8 hardware items in a background thread (`ft_auto`):

1. `LCD & BL` (`ft_display_run_lcd_check`) — checks display handle and exercises PWM backlight 50% -> restore.
2. `Battery` (`ft_power_run_test`) — samples `ADC_14` and checks VBAT range & charger fault GPIOs.
3. `TF Card` (`ft_sdcard_run_test`) — verifies `SD_CD`, mounts FatFs, writes/reads/verifies 64 KB.
4. `Audio` (`ft_audio_run_loopback_test`) — plays a 1.2 s `1 kHz` tone while simultaneously recording from the onboard mic, verifying `peak`, `rms`, and `1 kHz` tone energy ratio.
5. `Camera` (`ft_camera_start` -> first frame -> `ft_camera_stop`) — probes the DVP sensor, waits up to `3 s` for the first frame, then powers down and restores shared `I2C1`.
6. `Wi-Fi` (`ft_wifi_start_scan`) — waits asynchronously up to `10 s` for scan completion (`>= 1` AP).
7. `BLE` (`ft_ble_start_scan(3000)`) — waits asynchronously up to `6 s` (`>= 1` BLE device).
8. `USB / Info` (`ft_usb_run_test`) — checks USB enumeration and sends a neutral HID test report.

`Touch` remains interactive so operators can tap all 4 quadrants to verify the touch panel.

---

## 4. Serial CLI (`ft`) Usage

Default console print/CLI port is configured on `UART1` (`CONFIG_UART_PRINT_PORT=1`).

```text
ft status                         # Show all 9 item states & system info (heap/PSRAM/MAC/USB)
ft run <item|all>                 # Run item (lcd/touch/sd/audio/cam/bat/wifi/ble/usb/all)
ft bl <0-100|on|off>              # Set LCD backlight brightness
ft sd                             # Run TF/SD card read/write/verify test
ft audio [tone|rec|play|stop|loop|vol <0-100>] # Run audio test or set speaker volume (0..100%)
ft cam <start|stop|mirror [on|off]> # Start/stop DVP camera or toggle horizontal mirror
ft bat                            # Sample VBAT ADC_14 & TP4057 charger GPIOs
ft wifi                           # Trigger Wi-Fi AP scan
ft ble [stop|ms]                  # Start BLE scan (default 3000ms) or stop scan
ft usb                            # Check USB enumeration & send neutral HID report
ft pass <item> [msg]              # Manually mark an item PASS
ft fail <item> [msg]              # Manually mark an item FAIL
ft reset                          # Reset all test items to WAIT
```

---

## 5. Build & Flash

From `projects/box86_factory_test`:

```sh
cd projects/box86_factory_test
make bk7258
```

Output firmware package:

```text
projects/box86_factory_test/build/bk7258/box86_factory_test/package/all-app.bin
```

Flash directly via `make run` (automatically builds `bk7258` if `all-app.bin` does not exist; use `make bk7258 run` to rebuild and flash, or `PORT=/dev/ttyUSBx` to specify a serial port):

```sh
cd projects/box86_factory_test
make run
# or: make bk7258 run
# or: bk_loader download -i build/bk7258/*/package/all-app.bin -r
```
