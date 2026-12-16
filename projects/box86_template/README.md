# BOX86 Starter Template (`box86_template`)

[中文说明](README_CN.md)

Clean, ready-to-copy starter project for developing new firmware on the **BK7258 SMP 86-Box** board (`480x480` RGB LCD + `CHSC5xxx` capacitive touch + `GPIO_7` PWM backlight), built on `sdk/bk_avdk_smp`.

---

## 1. Quick Start (Copy for a New Project)

1. Copy the template directory to your new project name under `projects/`:

   ```sh
   cp -r projects/box86_template projects/my_box86_app
   ```

2. Update the CMake project name in `projects/my_box86_app/CMakeLists.txt`:

   ```cmake
   project(my_box86_app)
   ```

3. Build, flash, and open the serial monitor:

   ```sh
   cd projects/my_box86_app
   make bk7258 run tty   # or: make bk7258 && make run && make tty
   ```

4. Start coding your UI and application logic in:
   - `ap/app_ui.c` / `ap/app_ui.h` — LVGL v8 UI (`480x480`)
   - `ap/ap_main.c` — initialization, CLI, and background tasks

---

## 2. Project Structure

```text
box86_template/
├── CMakeLists.txt                   # Project name & build entry
├── Makefile                         # Points to sdk/bk_avdk_smp build system
├── pj_config.mk                     # Project make overrides
├── partitions/bk7258/
│   ├── auto_partitions.csv          # Flash partition layout
│   └── ram_regions.csv              # SRAM / PSRAM layout (16 MiB PSRAM)
├── cp/
│   ├── CMakeLists.txt
│   ├── cp_main.c                    # Boots CP1/SMP cores
│   └── config/bk7258/               # CP Kconfig & GPIO config
└── ap/
    ├── CMakeLists.txt               # AP sources & component dependencies
    ├── ap_main.c                    # Display/touch bring-up & CLI entry
    ├── app_ui.c / app_ui.h          # Starter LVGL v8 screen (counter + backlight slider)
    ├── bsp/
    │   ├── lcd_box86.c / .h         # 480x480 RGB666 LCD timing & device descriptor
    │   ├── lcd_backlight.c / .h     # PWM_ID_1 (GPIO_7) backlight driver
    │   └── tp_chsc5xxx.c / .h       # CHSC5xxx I2C1 capacitive touch driver
    └── config/bk7258_ap/
        ├── config                   # AP Kconfig (LVGL v8, Wi-Fi/BLE/DVP/Audio/FatFs/USB ready)
        └── usr_gpio_cfg.h           # Board pinmux & GPIO_PWM_MAP_TABLE
```

---

## 3. Pre-Configured Hardware Resources

- **RGB LCD (`480x480`)**: `lcd_device_box86` (`ap/bsp/lcd_box86.c`)
- **PWM Backlight**: `GPIO_7` / `PWM_ID_1` (`ap/bsp/lcd_backlight.c`, requires `# CONFIG_PWM_USE_DEFAULT_GPIO_MAP is not set`)
- **Touch Panel (`CHSC5xxx`)**: `I2C_ID_1` (`GPIO_0` SCL, `GPIO_1` SDA), `INT=GPIO_8`, `RST=GPIO_9` (`ap/bsp/tp_chsc5xxx.c`, requires `# CONFIG_TP is not set`)
- **Other Onboard Peripherals**: Pinmux in `ap/config/bk7258_ap/usr_gpio_cfg.h` and drivers in `ap/config/bk7258_ap/config` are pre-enabled for SDIO TF card (`GPIO_2/3/4`, `SD_CD=GPIO_6`), Audio (`PA_EN=GPIO_5`), DVP Camera (`DVP_EN=GPIO_28`, `RST=GPIO_50`, shared `I2C_ID_1`), Battery ADC (`ADC_14`/`GPIO_12`), Wi-Fi, BLE, and USB Device.

> [!NOTE]
> If your new project uses the DVP camera together with `CHSC5xxx` touch, note that `bk_dvp_close()` deinitializes shared `I2C_ID_1`. Re-initialize `I2C_ID_1` (100 kHz) after closing the camera to keep touch working (see `projects/box86_factory_test/ap/factory_test/ft_camera.c`).

---

## 4. Build, Flash & Serial Monitor

Build inside the project directory:

```sh
cd projects/box86_template
make bk7258
```

Output firmware package:

```text
projects/box86_template/build/bk7258/box86_template/package/all-app.bin
```

Flash directly via `make run` (automatically builds `bk7258` first if `all-app.bin` does not exist yet; use `PORT=/dev/ttyUSBx` to specify a serial port, or `make bk7258 run` to rebuild and flash):

```sh
cd projects/box86_template
make run
# or specify serial port / rebuild + flash:
# make run PORT=/dev/ttyUSB0
# make bk7258 run
```

Equivalent `bk_loader` command:

```sh
bk_loader download -i build/bk7258/*/package/all-app.bin -r
```

Open the interactive serial monitor via `make tty` ([tools/bk_monitor.py](../../tools/bk_monitor.py), 115200 baud by default, auto-detects the available serial port, with basic reset and CLI interaction):

```sh
cd projects/box86_template
make tty
# Specify port/baud/flags, or combine with build & flash:
# make tty PORT=/dev/ttyUSB0 BAUD=115200
# make tty MONITOR_FLAGS="--reset"     # reset target on connect
# make tty MONITOR_FLAGS="-t"          # enable timestamps on startup
# make run tty                         # flash then open monitor
# make bk7258 run tty                  # build, flash, then open monitor
```

Monitor shortcuts:

- `Ctrl+]` — Exit monitor
- `Ctrl+R` — Reset target (RTS pulse + serial reboot command)
- `Ctrl+T` — Toggle timestamps (off by default)

Serial CLI example (`UART1`, 115200 baud):

```text
app                 # Print free heap / PSRAM info
app bl <0-100>      # Adjust LCD backlight brightness
```
