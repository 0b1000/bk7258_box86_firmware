# BOX86 Bilibili TV

[中文](README_CN.md)

This firmware runs a Bilibili player on the BK7258 BOX86. Connect to Wi-Fi to browse recommendations and popular videos on the 480×480 touchscreen. The search keyboard supports Pinyin. You can also play compatible MP4 and MOV files from a TF card. If a filename contains a Bilibili video ID, the BOX86 plays that file when you open the matching video card.

During playback you can pause, drag the progress bar, or skip 10 seconds in either direction. Tap the video to adjust brightness and volume. You can turn off danmaku or adjust its density and opacity.

## What you need

- A BK7258 BOX86 with 16 MiB of PSRAM, a 480×480 display, and a CHSC5xxx touchscreen.
- A FAT32 TF card for the font, local videos, settings, and caches.
- A Linux computer and a data cable or serial adapter for the BOX86 UART0 port.

## Build and flash

### Download the source

These steps use Ubuntu 22.04. Install Git, then clone the repository and its SDK submodule.

```sh
sudo apt install git
git clone --recurse-submodules https://github.com/0b1000/box86_firmware.git
cd box86_firmware
```

If you already have the repository, run `git submodule update --init --recursive` from its root to check out the SDK version this project uses.

### Install build dependencies

Install Make, CMake, Ninja, Python, and the ARM cross compiler and libraries.

```sh
sudo apt install make cmake ninja-build python3 \
  gcc-arm-none-eabi binutils-arm-none-eabi libnewlib-arm-none-eabi \
  libstdc++-arm-none-eabi-newlib
```

The SDK looks for the toolchain in `/opt/gcc-arm-none-eabi-10.3-2021.10/bin`. The system packages install the `arm-none-eabi-*` tools in `/usr/bin`. If the SDK path does not exist yet, link its toolchain directory to `/usr`.

```sh
sudo ln -sT /usr /opt/gcc-arm-none-eabi-10.3-2021.10
```

From the repository root, use `uv` to create and activate `.venv`. Install the Python dependencies for SDK packaging, the serial monitor, and the transcoder together. Run the remaining commands in this environment. In a new terminal, run `. .venv/bin/activate` from the repository root to reactivate it. [Install uv](https://docs.astral.sh/uv/getting-started/installation/)

```sh
uv venv .venv
. .venv/bin/activate
uv pip install pycryptodome click future click-option-group \
  'cryptography>=40' Jinja2 PyYAML cbor2 intelhex pyserial Pillow
```

### Build the firmware

Run these commands from the repository root. The build writes `build/bk7258/box86_bilibili_tv/package/all-app.bin` in the project directory.

```sh
cd projects/box86_bilibili_tv
make bk7258
```

### Flash and read the boot log

Connect UART0 to your computer. In BKFIL, select the serial port and the `all-app.bin` you just built. After flashing, open a serial monitor at 115200 baud to read the boot log. [Download BKFIL](https://dl.bekencorp.com/tools/bkfil/v4)

Install `bk_loader`, then run the command below from the project directory with `.venv` active. Make builds, flashes, and opens the serial monitor. Replace `/dev/ttyUSB0` with your serial port.

```sh
make bk7258 run tty PORT=/dev/ttyUSB0
```

To read the log on its own, run `make tty PORT=/dev/ttyUSB0`. Press `Ctrl+]` to exit. [Serial monitor](../../tools/bk_monitor.py)

## First boot

1. On your computer, check that **the TF card uses FAT32**. If you need to reformat the card, back up its files first, then select FAT32.
2. Copy `bili-cjk-14.bin` to `bilibili/fonts/` on the TF card. The BOX86 loads the font at boot to display the full Chinese interface. [Download the font](fonts/bili-cjk-14.bin) · [Font documentation](fonts/README.md)
3. Put a video in the root of the card. Insert the card and power on the BOX86. With no saved Wi-Fi network, it opens the Local tab, labeled "本地". Tap a filename to play it. Pull down at the top of the list to find videos you add later.
4. Tap the gear in the top right, then select "无线网络" in Settings. Scan for your Wi-Fi network or add it manually. Once connected, the BOX86 saves the settings to the TF card and reconnects at the next boot.

You can select saved connections in both the Wi-Fi and transcoding settings.

### Convert a local video

If an MP4 won't play, make a compatible copy with FFmpeg. This command keeps the aspect ratio, encodes H.264 Baseline at up to 640×480, and converts the audio to AAC-LC.

```sh
ffmpeg -i input.mp4 \
  -vf "scale=640:480:force_original_aspect_ratio=decrease:force_divisible_by=2" \
  -r 24 -c:v libx264 -profile:v baseline -pix_fmt yuv420p -refs 2 \
  -maxrate 1500k -bufsize 300k -c:a aac -profile:a aac_low \
  -movflags +faststart box86.mp4
```

Local H.264 files need progressive video and can use up to three reference frames. For MJPEG in MOV files, the BOX86 has a hardware decoder. Use Baseline JPEG with 4:2:2 sampling and a width divisible by 32. Convert H.264 High Profile files first or play them through the PC transcoder.

## Watch online with a PC transcoder

Your computer runs FFmpeg and the BOX86 plays the resulting video and audio. Both devices need to be on the same local network.

1. Install FFmpeg and put `ffmpeg` on your `PATH`. On the build computer, use the `.venv` you already activated. On a separate computer, run `uv venv .venv` from the repository root there, activate it, then run `uv pip install Pillow`. On Windows PowerShell, activate it with `.\.venv\Scripts\Activate.ps1`.
2. Run this command from the project directory. Use your computer's local IPv4 address for `--bind` and the BOX86 address for `--panel`. Look up the BOX86 address in your router's device list.

   ```sh
   python tools/mjpeg_server.py --bind 192.168.1.20 --panel 192.168.1.30
   ```

3. The server prints the path to its password file. Open the file, then select "转码服务" in Settings on the BOX86. Tap the refresh icon beside nearby services, select your computer, and enter the password. You can also add the service at `http://192.168.1.20:8765/bilibili`. Replace the IP address in the URL with your computer's address.
4. Open a video from recommendations, popular videos, or search results. If a TF card is present, the BOX86 saves the transcoded video and audio in segments and reads those segments when you replay or seek.

If the service does not appear, check both IP addresses. The computer's firewall needs to allow TCP 8765 for playback and UDP 8766 for discovery. The service generates a password on first launch. Use `--token` to set your own. [Transcoder script](tools/mjpeg_server.py)

## Manage the TF card over USB

Connect the BOX86 USB1 port to your computer. In the Storage section of Settings, turn on "共享存储". The computer has exclusive access to the card while sharing is on. Eject the disk on the computer before turning sharing off. Pull down on the Local tab to rescan the card.

| TF card path | Contents |
| --- | --- |
| Card root | MP4 and MOV files |
| `bilibili/fonts/` | Chinese font |
| `bilibili/configs/settings.cfg` | Saved connections, passwords, and playback settings |
| `bilibili/covers/` | Cover images |
| `bilibili/danmakus/` | Danmaku |
| `bilibili/videos/` | Transcoded video and audio segments |

Open "缓存管理" in the Storage section to see how much space each cache uses or clear it. The three caches share a 128 MiB limit by default. You can change the limit on the same screen.

## Serial commands

Send commands over UART0 at 115200 baud. Run `ap_cmd app` to list them.

```text
ap_cmd app config
ap_cmd app play /sd0/box86.mp4
ap_cmd app scan wifi
ap_cmd app scan server
ap_cmd app cache
```

## Code credits

The firmware uses the BOX86 template and Beken Armino SMP. LVGL v9 draws the interface. YuzukiHD/zephyr-components provides the Bilibili API signing code and some response parsers. The firmware uses h264bsd to decode H.264 in software. [Bilibili API code](ap/bilibili/api/README.md) · [h264bsd](ap/bilibili/platform/media/decoder/README.md)
