# TF 卡字库

把 [bili-cjk-14.bin](bili-cjk-14.bin) 复制到 FAT32 TF 卡的 `bilibili/fonts/` 目录，与弹幕目录 `bilibili/danmakus/` 同级。开机或结束 USB 存储共享时，固件将文件读入 PSRAM 并校验，再用 LVGL v9.3 Binfont 加载。渲染使用 14 px、4 位灰阶抗锯齿位图。内置中文字库覆盖开机提示和本地页的存储卡提示。其余中文内容使用 TF 卡字库。

位图源自 [Noto Sans CJK SC Regular](https://github.com/notofonts/noto-cjk/tree/main/Sans/OTF/SimplifiedChinese)，覆盖 44,810 个字符。原版 OTF 的 SHA-256 为 `2c76254f6fc379fddfce0a7e84fb5385bb135d3e399294f6eeb6680d0365b74b`。字库随附 [SIL Open Font License 1.1](NOTO-OFL.txt)。

在项目根目录使用 LVGL 官方转换器构建。

```sh
pnpm dlx lv_font_conv@1.5.3 --font NotoSansCJKsc-Regular.otf \
  -r '0x20-0xD7FF,0xE000-0x10FFFF' --size 14 --bpp 4 --format bin \
  --no-compress --no-kerning -o fonts/bili-cjk-14.bin
```

`bili-cjk-14.bin` 的 SHA-256 为 `20bd154fa55bff54bbb5908e29736ffb6b0230b2b4b1078dbf26c42fd392790b`。重新生成字库时需同步固件里的长度和校验值。
