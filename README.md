# H.265 解码器与播放器

Windows x64，输入为 Annex B 格式的 H.265 / HEVC 裸码流。源文件会整体读入内存。MP4、MKV 等容器需先提取视频流。

[本机测速与历史版本比较](BENCHMARK.md)

## 播放器

双击 `build-release/player.exe`，点“选择文件”或把视频拖进窗口。也可以在命令行执行 `.\build-release\player.exe -i .\test.h265`。原来的 `msvcexplme.exe -i 文件名` 仍可用。

| 操作 | 快捷键或鼠标 |
| --- | --- |
| 打开或更换文件 | Ctrl+O、拖放 |
| 播放、暂停、播完重播 | 空格 |
| 停止并回到首帧 | S |
| 跳到指定位置 | 点击或拖动进度条，松开后从最近的独立关键帧解到目标帧 |
| 后退、前进 5 秒 | 左、右方向键 |
| 调速 | − 和 +，范围 0.25× 到 4×。点击倍速数字或按 0 恢复原速 |
| 显示或收起媒体信息 | I |
| 切换全屏 | 双击画面、F 或 F11，Esc 退出 |

播放器按显示顺序解码，最多预存三张转色后的画面。码流未给出帧率时按 25 fps 播放并标注“估算”，这时显示的时长和时间位置也按该速率计算。信息栏的“本次解码”统计从打开或最近一次跳转所用的关键帧到当前画面，含定位时解出的过渡帧。耗时统计解码调用时间，扣除转色和等待。批量测速请使用 `decoder.exe`。

## 构建和验证

在装有 CMake 3.28+ 和 MinGW-w64 的 PowerShell 中执行。

```powershell
cmake --preset mingw-release
cmake --build --preset mingw-release -j 4
ctest --test-dir build-release --output-on-failure
.\build-release\player.exe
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
