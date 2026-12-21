# BK7258 BOX86 Firmware 开发指南

本文档面向开发者与 AI Agent，用于快速了解仓库边界、子模块同步、通用构建工具与 SDK 升级流程。各子项目的模块细节请查看对应目录下的 `DEVELOPMENT.md`。

## 1. 仓库结构

```text
box86_firmware/
├── .gitmodules                    # 上游子模块定义
├── tools/
│   └── bk_monitor.py              # 通用串口监视器（115200，Ctrl+] 退出 / Ctrl+R 复位 / Ctrl+T 时间戳）
├── sdk/
│   └── bk_avdk_smp/               # 只读上游 BK7258 SMP SDK 子模块
├── third_party/
│   └── retro-go/                  # 只读上游 Retro-Go 子模块
└── projects/
    ├── box86_retro_go/            # Retro-Go 移植（含 patches/bk7258.patch 与 tools/retro_go_patch.py）
    ├── box86_usb_display/         # CherryUSB 复合副屏固件
    ├── box86_bilibili_tv/         # Bilibili 播放器（LVGL v9 + PC 转码）
    ├── box86_template/            # 新工程启动模板（LVGL v8）
    ├── box86_factory_test/        # 工厂测试固件
    └── widgets_v9/                # LVGL v9 示例
```

## 2. 硬性约束

1. **禁止直接修改上游子模块**：`sdk/bk_avdk_smp` 与 `third_party/retro-go` 必须保持干净。
2. 对 Retro-Go 的任何修改必须在 `projects/box86_retro_go/` 中通过 `make update-patch` 落到 `patches/bk7258.patch`。
3. 所有工程共用一套标准 `Makefile` 目标：`make bk7258`、`make run PORT=/dev/ttyUSB0`、`make tty PORT=/dev/ttyUSB0`（支持组合调用，如 `make bk7258 run tty PORT=/dev/ttyUSB0`）。

## 3. 克隆与子模块同步

```sh
git clone --recursive <repo-url>
```

已克隆或拉取更新后：

```sh
git pull
git submodule update --init --recursive
```

> 建议本地执行一次 `git config submodule.recurse true`，使 `git pull` / `git checkout` 自动同步子模块。

## 4. 新建项目与子项目开发入口

基于模板快速创建新工程：

```sh
cp -r projects/box86_template projects/my_box86_app
# 修改 projects/my_box86_app/CMakeLists.txt 中的 project(my_box86_app)
cd projects/my_box86_app
make bk7258 run tty PORT=/dev/ttyUSB0
```

各子项目开发指南：

* [projects/box86_retro_go/DEVELOPMENT.md](projects/box86_retro_go/DEVELOPMENT.md)
* [projects/box86_usb_display/DEVELOPMENT.md](projects/box86_usb_display/DEVELOPMENT.md)
* [projects/box86_bilibili_tv/DEVELOPMENT.md](projects/box86_bilibili_tv/DEVELOPMENT.md)
* [projects/box86_template/DEVELOPMENT.md](projects/box86_template/DEVELOPMENT.md)

## 5. 升级上游 SDK（`sdk/bk_avdk_smp`）

1. 在子模块内拉取并切换到目标版本：
   ```sh
   cd sdk/bk_avdk_smp
   git fetch origin --tags
   git checkout <target-branch-tag-or-commit>
   ```
   如遇陈旧 `.pyc` 或未跟踪中间文件阻碍切换，在子模块内先执行 `git clean -fd`。
2. 回到各工程执行 `make clean && make bk7258` 验证兼容性，重点检查：
   * Kconfig 差异（保持 `# CONFIG_TP is not set` 与 `# CONFIG_PWM_USE_DEFAULT_GPIO_MAP is not set`）；
   * 触控弱符号 `drv_tp_read` 是否仍链接到 `tp_chsc5xxx.c.obj`；
   * `bk_dvp`（复用 `I2C_ID_1`）、`audio_play`/`audio_record`、BLE/Wi-Fi API。
3. 在主仓库提交子模块指针更新：
   ```sh
   cd ../..
   git add sdk/bk_avdk_smp
   git commit -m "chore(sdk): bump bk_avdk_smp to <tag-or-short-hash>"
   ```
4. 回滚：`git checkout <previous-main-commit> && git submodule update --init --recursive`。
