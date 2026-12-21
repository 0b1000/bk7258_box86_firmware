---
name: box86-release-package
description: >-
  Package BK7258 BOX86 firmware binaries, fonts, transcoder script, optional
  Windows USB display driver, user READMEs, and a user-facing CHANGELOG into a
  dated release zip. Use when the user asks to package, bundle, or release the
  BOX86 firmware attachments.
---

# BOX86 Firmware Release Packaging

Use this workflow to build a clean, user-ready release zip for the three BOX86
firmwares (`box86_bilibili_tv`, `box86_usb_display`, `box86_retro_go`).

## Output Layout

The archive filename and top-level directory must both include the date:

```text
box86_firmware_YYYYMMDD.zip
└── box86_firmware_YYYYMMDD/
    ├── CHANGELOG.md
    ├── box86_bilibili_tv/
    │   ├── all-app.bin
    │   ├── bili-cjk-14.bin
    │   ├── NOTO-OFL.txt
    │   ├── mjpeg_server.py
    │   └── README.md            # copied from projects/box86_bilibili_tv/USAGE.md
    ├── box86_usb_display/
    │   ├── all-app.bin
    │   ├── xfz1986_usb_graphic_250224_rc_sign.exe   # included when --driver is provided
    │   └── README.md            # copied from projects/box86_usb_display/USAGE.md
    └── box86_retro_go/
        ├── all-app.bin
        └── README.md            # copied from projects/box86_retro_go/USAGE.md
```

Default output directory: `build/release` (override with `--output-dir <dir>` when the user specifies another location, such as a Downloads folder).

## Procedure

1. **Confirm firmware binaries exist** (build with `make -C projects/<name> bk7258` only if missing or outdated):
   - `projects/box86_bilibili_tv/build/bk7258/box86_bilibili_tv/package/all-app.bin`
   - `projects/box86_usb_display/build/bk7258/box86_usb_display/package/all-app.bin`
   - `projects/box86_retro_go/build/bk7258/box86_retro_go/package/all-app.bin`

2. **Collect real git history** for all three projects:
   ```sh
   for p in box86_bilibili_tv box86_usb_display box86_retro_go; do
     echo "=== $p ==="
     git log --no-merges --date=short --pretty=format:"%ad %h %s" -n 20 -- "projects/$p"
   done
   ```

3. **Draft a user-facing `CHANGELOG.md`** (save to a temporary file):
   - **Include ONLY user-perceivable software improvements** (new features, noticeable smoothness/resolution/stability improvements, user-visible bug fixes).
   - **Exclude** docs splits, refactors, build/patch scripts, and internal implementation jargon (e.g. `DMA2D`, `SWAR`, `SRAM`, `SOF`, `MUSB`, `bInterval`, `MEM_DEBUG`).
   - Ground every item in real commits; never invent changes.
   - Group by firmware and date in concise, plain Chinese.

4. **Run the packaging script**:
   ```sh
   python3 .agents/skills/box86-release-package/scripts/package_release.py \
     --changelog <changelog-file> \
     --output-dir <output-dir> \
     --driver <driver-installer-path>
   ```
   Optional flags:
   - `--date YYYYMMDD` (defaults to today)
   - `--output-dir <dir>` (defaults to `build/release`)
   - `--driver <path>` (optional; omit to package without the Windows driver)

5. **Verify & report**:
   - The script runs `zipfile.testzip()` automatically and prints every entry with byte size.
   - Delete any obsolete undated/earlier zip only if the user asked to replace it.
   - Report the final zip path, size, and summary of contents.
