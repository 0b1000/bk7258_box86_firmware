# LVGL Widgets v9 Project Overview (`box86` Board Adaptation)

This project runs the official LVGL v9 widgets demo (`lv_demo_widgets()`) on the BK7258 BOX86 board (`480x480` RGB666 LCD + PWM backlight + CHSC5xxx capacitive touch).

## 1. Directory Layout
```text
widgets_v9/
├── CMakeLists.txt                       # Top-level CMake entry (project(widgets_v9))
├── Makefile                             # Make build entry (points to ../../sdk/bk_avdk_smp)
├── ap/                                  # AP-core application sources
│   ├── ap_main.c                        # LVGL v9, box86 LCD, PWM backlight, CHSC5xxx touch, and widgets demo init
│   ├── bsp/                             # Self-contained board support drivers
│   │   ├── lcd_box86.c/.h               # 480x480 RGB666 panel descriptor (lcd_device_box86)
│   │   ├── lcd_backlight.c/.h           # PWM/GPIO backlight driver
│   │   └── tp_chsc5xxx.c/.h             # CHSC5xxx touch driver (overrides weak drv_tp_read)
│   └── config/bk7258_ap/                # Trimmed AP-side config and usr_gpio_cfg.h
├── cp/                                  # CP-core config and usr_gpio_cfg.h (UART0 on GPIO_10/11)
└── partitions/                          # Flash and RAM layout
```

## 2. Hardware & Pin Mapping
- **Display**: `lcd_device_box86` (`480x480`, `PIXEL_FMT_RGB565` source, `PIXEL_FMT_RGB666` output) on RGB666 pins (`GPIO_14, 16..26, 40..48, 53`).
- **Backlight**: `GPIO_7` mapped to `PWM_ID_1` via `GPIO_PWM_MAP_TABLE` in `ap/config/bk7258_ap/usr_gpio_cfg.h` (`CONFIG_PWM=y`, `CONFIG_PWM_USE_DEFAULT_GPIO_MAP=n`).
- **Touch**: `CHSC5xxx` (`ap/bsp/tp_chsc5xxx.c`) over hardware `I2C_ID_1` (`GPIO_0` SCL, `GPIO_1` SDA), `INT=GPIO_8`, `RST=GPIO_9`. `CONFIG_TP` is disabled and `tp_chsc5xxx.c` overrides the weak `drv_tp_read()` in `lvgl_v9/porting/lv_port_indev.c`.
- **Safe Pin States**: Unused power/amplifier pins (`GPIO_5` PA_EN, `GPIO_28` DVP_EN) are configured as output low with pull-down on AP; CP removes the conflicting `GPIO_5` pull-up and keeps `UART0` (`GPIO_10/11`).
- **Trimmed Config**: Audio, DVP camera, SD card/FatFs, SARADC, USB, BT/BLE, Wi-Fi STA/AP, and unused SDK LCD/TP drivers are disabled in `ap/config/bk7258_ap/config`.

## 3. Build
```sh
cd projects/widgets_v9
make bk7258
```

Generated binaries:
- Combined firmware: `projects/widgets_v9/build/bk7258/widgets_v9/package/all-app.bin`
- OTA firmware: `projects/widgets_v9/build/bk7258/widgets_v9/package/app_pack.rbl`

## 4. Runtime Flow
1. `bk_init()` and `media_service_init()` initialize core services and enable PSRAM voting.
2. `lvgl_app_widgets_init()` allocates frame buffers, opens `lcd_device_box86` via `bk_display_rgb_new()`/`bk_display_open()`, initializes `lv_vendor_init()`, turns on `GPIO_7`/`PWM_ID_1` backlight via `bk_lcd_backlight_init()`/`bk_lcd_backlight_on()`, opens `CHSC5xxx` touch via `drv_tp_open(480, 480, TP_MIRROR_NONE)`, creates `lv_demo_widgets()`, and starts `lv_vendor_start()`.
3. Tap or scroll through the UI to verify LVGL v9 widgets and touch response (debug logs on `UART1`).

## 5. Troubleshooting
- **Blank screen or dim display**: Check `GPIO_7` (`PWM_ID_1`) backlight configuration and RGB666 pin mapping in `ap/config/bk7258_ap/usr_gpio_cfg.h`.
- **Touch not responding**: Verify `I2C_ID_1` (`GPIO_0/1`), `INT=GPIO_8`, `RST=GPIO_9`, and confirm `drv_tp_read` / `drv_tp_open` are linked from `tp_chsc5xxx.c.obj` in `app.map` (`# CONFIG_TP is not set`).
