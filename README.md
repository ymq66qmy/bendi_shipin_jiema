# H.265 解码器与播放器

仅使用仓库自带的海思 HiSi H.265 解码库（Windows x64，8/10 位 YUV 4:2:0），播放器和命令行工具共用同一套解码代码。输入为 Annex B 格式的 H.265 / HEVC 裸码流。源文件会整体读入内存。MP4、MKV 等容器需先提取视频流。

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

构建直接链接 `Windows/10bit_version/Library/x64/dll/SS_H265dec_Win64D.lib`，自动复制同目录下的 DLL，无需下载其他解码库。运行时请保留 exe 旁的 DLL。入口在 `src/decoder.cpp`，通过 `SS_H265D_Create`、`SS_H265D_DecodeFrame`、`SS_H265D_Delete` 管理解码。原先的 `main.c` 和 `convert_rgb.*` 保留供历史版本对照。

## 测速

| 选项 | 用途 |
| --- | --- |
| `-i 路径` | 打开裸码流，支持中文路径 |
| `--repeat 5` | 文件读入一次，解码五次，报告中位数 |
| `--jobs N` | 同时解码 N 个独立图像组，上限为可独立解码的分组数 |
| `--threads 1` 或 `--threads 2` | 分别选择海思 SDK 的单线程或多线程模式。单独指定时只启用一个解码通道 |
| `--verify` | 额外与连续单线程解码逐帧比对 Y、U、V 有效像素 CRC32C，校验耗时独立于测速 |

`frames` 只统计解码器实际输出的图像。程序在末尾排空重排缓冲区，遇到解码错误、缺帧或校验不符时返回非零。帧号按显示顺序计算。只有同时包含 VPS、SPS、PPS 和 IDR 的位置才作为独立分组起点。全 IDR 码流上观察到海思 SDK 重建通道会改变部分输出像素，因此这类文件保持单通道连续解码。拖动时也从头解码至指定帧，较长的文件可能需要等待。

`decode_ms` 包括解码器创建、提交、排空和回收。它不包含文件读取和建索引（`read_index_ms`），也不含转色、显示和等待。两部分相加为 `total_ms`。吞吐率 `fps` 按实际帧数除以解码秒数计算，`source_fps` 是码流声明的播放帧率，缺失时显示 unknown。
