# BK7258 BOX86 Firmware

[中文说明](README_CN.md)

Standalone firmware repository referencing upstream [`bekencorp/bk_avdk_smp`](https://github.com/bekencorp/bk_avdk_smp) (pinned at `267759c4`) as a Git submodule with zero SDK modifications.

The BOX86 Retro-Go project also references [`ducalex/retro-go`](https://github.com/ducalex/retro-go) as a Git submodule pinned at `4ced120`.

## Repository Layout

```text
box86_firmware/
├── .gitmodules                   # Upstream submodule definitions
├── sdk/
│   └── bk_avdk_smp/              # Read-only upstream BK7258 SDK submodule
├── third_party/
│   └── retro-go/                 # Upstream Retro-Go submodule
└── projects/
    ├── box86_factory_test/       # 86-Box factory test firmware & self-contained BSP
    └── box86_retro_go/           # Retro-Go port for BOX86
```

## Clone & Submodule Sync

```sh
git clone --recursive <repo-url>
```

If already cloned without `--recursive`, or after pulling updates from teammates:

```sh
git pull
git submodule update --init --recursive
```

> Tip: run `git config submodule.recurse true` once locally so `git pull` / `git checkout` automatically keep `sdk/bk_avdk_smp` in sync.

## Build & Flash (`box86_factory_test`)

```sh
cd projects/box86_factory_test
make bk7258
```

Output firmware: `projects/box86_factory_test/build/bk7258/box86_factory_test/package/all-app.bin`

Detailed hardware pinout, LVGL UI, and `ft` CLI documentation are in [projects/box86_factory_test/README.md](projects/box86_factory_test/README.md).

## Upgrading the Upstream SDK (`sdk/bk_avdk_smp`)

1. **Fetch and checkout the target SDK version inside the submodule:**

   ```sh
   cd sdk/bk_avdk_smp
   git fetch origin --tags
   git checkout origin/release/v3.1.1   # or a specific release tag / commit
   ```

   If stale `.pyc` or untracked build intermediates block checkout, clean them first inside the submodule (`git clean -fd`).

2. **Clean build and verify compatibility:**

   ```sh
   cd ../../projects/box86_factory_test
   make clean
   make bk7258
   ```

   Check these integration points when bumping the SDK:
   - **Kconfig refresh**: inspect any diff in `projects/box86_factory_test/ap/config/bk7258_ap/config` and `cp/config/bk7258/config`, and keep `# CONFIG_TP is not set`.
   - **Touch weak symbol**: confirm `drv_tp_read` in `ap/components/lvgl/lvgl_v8/porting/lv_port_indev.c` remains weak and links to `tp_chsc5xxx.c.obj` in `app.map`.
   - **USB HID macro workaround**: check whether `gpio_dev_unprotect_unmap=gpio_dev_unmap` in `projects/box86_factory_test/CMakeLists.txt` is still needed.
   - **Peripheral APIs**: verify `bk_dvp` (including `I2C_ID_1` sharing with touch), `audio_play`/`audio_record`, and BLE GAP APIs build and pass on hardware.

3. **Commit the updated SDK pointer in the main repo:**

   ```sh
   cd ../..
   git status
   git add sdk/bk_avdk_smp
   # Also stage refreshed project Kconfig files if updated cleanly
   git commit -m "chore(sdk): bump bk_avdk_smp to <tag-or-short-hash>"
   ```

4. **Rollback if needed:**

   ```sh
   git checkout <previous-main-commit>
   git submodule update --init --recursive
   ```
