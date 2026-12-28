# H.265 解码器

Windows x64，输入为 Annex B 格式的 H.265 / HEVC 裸码流。源文件会整体读入内存。MP4、MKV 等容器需先提取视频流。

[本机测速与历史版本比较](BENCHMARK.md)

## 构建和验证

在装有 CMake 3.28+ 和 MinGW-w64 的 PowerShell 中执行。

```powershell
cmake --preset mingw-release
cmake --build --preset mingw-release -j 4
ctest --test-dir build-release --output-on-failure
.\build-release\decoder.exe -i .\test.h265 --repeat 5
```

首次配置会下载固定版本的 FFmpeg 8.1 Windows x64 LGPL 共享库并核对 SHA-256。离线构建可用 `cmake --preset mingw-release -DFFMPEG_ROOT=D:/ffmpeg` 指向含有 bin、lib、include 的解压目录。运行时请保留 exe 旁的 DLL。旧版海思和 OpenCV 源文件仍保留在仓库，当前构建入口在 `src/`。

## 测速

| 选项 | 用途 |
| --- | --- |
| `-i 路径` | 打开裸码流，支持中文路径 |
| `--repeat 5` | 文件读入一次，解码五次，报告中位数 |
| `--jobs N` | 同时解码 N 个独立图像组，上限为可独立解码的分组数 |
| `--threads N` | 每个解码器的帧线程数。单独指定时只用一个解码器 |
| `--qsv` | 显式测试 Intel Quick Sync，需可用的核显和驱动 |
| `--verify` | 额外与连续单线程解码逐帧比对 Y、U、V 有效像素 CRC，校验耗时独立于测速 |

`frames` 只统计解码器实际输出的图像。程序在末尾排空重排缓冲区，遇到解码错误、缺帧或校验不符时返回非零。帧号按显示顺序计算。仅包含完整 VPS、SPS、PPS 和 IDR 的位置可以独立启动解码器，其他位置沿用前面的参考帧。

`decode_ms` 包括解码器创建、提交、排空和回收。它不包含文件读取和建索引（`read_index_ms`），也不含转色、显示和等待。两部分相加为 `total_ms`。吞吐率 `fps` 按实际帧数除以解码秒数计算，`source_fps` 是码流声明的播放帧率，缺失时显示 unknown。

