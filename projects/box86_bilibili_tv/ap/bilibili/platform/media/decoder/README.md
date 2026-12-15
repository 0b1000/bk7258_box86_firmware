# H.264 软件解码

`h264bsd/` 来自 [oneam/h264bsd](https://github.com/oneam/h264bsd/tree/42bcb5d753ad86d84903354bf3c68423c28adb7b)，许可证见该目录的 `LICENSE.md` 和 `LICENSE.Apache-2.0`。

Box86 将解码器缓冲区分配在 AP PSRAM。解码器接受逐行 H.264 Baseline/CAVLC，编码尺寸上限为 640×480，最多使用三个参考帧，输出裁剪后的平面 YUV420。播放器需在下一次调用解码器前使用或复制输出。启用 `BILI_H264_HOST_TEST` 可在主机上使用 libc 分配器。

640×480、三个参考帧时，四个 YUV420 缓冲区占约 1.76 MiB。加上宏块和参数集，单个解码器最多申请约 2.10 MiB，另有分配器开销。
