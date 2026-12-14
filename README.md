# BK7258 BOX86 Firmware

Standalone firmware repository referencing upstream `bekencorp/bk_avdk_smp` (`267759c4`) as a Git submodule with zero SDK modifications.

## Clone

```sh
git clone --recursive <repo-url>
```

If already cloned without `--recursive`:

```sh
git submodule update --init --recursive
```

## Build (`box86_factory_test`)

```sh
cd projects/box86_factory_test
make bk7258
```

Output firmware: `projects/box86_factory_test/build/bk7258/box86_factory_test/package/all-app.bin`
