# BK7258 BOX86 固件仓库

[English README](README.md)

本仓库为独立固件业务仓库，以 Git Submodule 方式只读引用原厂 [`bekencorp/bk_avdk_smp`](https://github.com/bekencorp/bk_avdk_smp)（当前锁定 `267759c4`），保持对原厂 SDK **零修改**。

BOX86 Retro-Go 工程另以 Git Submodule 方式引用 [`ducalex/retro-go`](https://github.com/ducalex/retro-go)，当前锁定 `4ced120`。

## 目录结构

```text
box86_firmware/
├── .gitmodules                   # 上游子模块配置
├── sdk/
│   └── bk_avdk_smp/              # 原厂 BK7258 SDK 子模块（只读，不修改）
├── third_party/
│   └── retro-go/                 # Retro-Go 上游子模块
└── projects/
    ├── box86_factory_test/       # 86 盒产测固件与工程内自包含 BSP 驱动
    └── box86_retro_go/           # BOX86 的 Retro-Go 移植工程
```

## 克隆与拉取同步

```sh
git clone --recursive <repo-url>
```

若克隆时未带 `--recursive`，或团队成员更新代码后同步子模块：

```sh
git pull
git submodule update --init --recursive
```

> 建议在本机执行一次 `git config submodule.recurse true`，之后 `git pull` / `git checkout` 会自动同步更新 `sdk/bk_avdk_smp`。

## 编译与烧录 (`box86_factory_test`)

```sh
cd projects/box86_factory_test
make bk7258
```

编译生成的合包固件位于：`projects/box86_factory_test/build/bk7258/box86_factory_test/package/all-app.bin`。

硬件引脚映射、LVGL 界面及 `ft` 串口命令详情见 [projects/box86_factory_test/README_CN.md](projects/box86_factory_test/README_CN.md)。

## 后续同步升级原厂 SDK (`sdk/bk_avdk_smp`)

1. **进入子模块拉取并切换到目标 SDK 版本：**

   ```sh
   cd sdk/bk_avdk_smp
   git fetch origin --tags
   git checkout origin/release/v3.1.1   # 或指定 release tag / commit
   ```

   若因编译产生的 `.pyc` 等未跟踪文件阻碍切换，可先在子模块内执行 `git clean -fd`。

2. **清理并全量重编验证：**

   ```sh
   cd ../../projects/box86_factory_test
   make clean
   make bk7258
   ```

   升级 SDK 时建议重点核对以下 4 处兼容点：
   - **Kconfig 自动刷新**：检查 `projects/box86_factory_test/ap/config/bk7258_ap/config` 与 `cp/config/bk7258/config` 的变更，并确保 `# CONFIG_TP is not set` 保持关闭。
   - **触摸弱符号覆盖**：确认 `ap/components/lvgl/lvgl_v8/porting/lv_port_indev.c` 中的 `drv_tp_read` 仍可被工程内 `tp_chsc5xxx.c.obj` 覆盖（可在 `app.map` 中核查）。
   - **USB HID 宏兼容**：确认 `projects/box86_factory_test/CMakeLists.txt` 中的 `gpio_dev_unprotect_unmap=gpio_dev_unmap` 是否仍需保留。
   - **外设接口与实机验证**：验证 `bk_dvp`（及与触摸共用 `I2C_ID_1` 的恢复逻辑）、`audio_play`/`audio_record` 全双工回环及 BLE GAP 接口编译与实机跑测通过。

3. **在主仓提交新的 SDK 指针：**

   ```sh
   cd ../..
   git status
   git add sdk/bk_avdk_smp
   # 若 Kconfig 合理刷新了工程 config，一并 git add
   git commit -m "chore(sdk): bump bk_avdk_smp to <tag或短hash>"
   ```

4. **版本回退：**

   ```sh
   git checkout <旧的主仓commit>
   git submodule update --init --recursive
   ```
