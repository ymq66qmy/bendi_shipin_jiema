# H.265 解码器与播放器

播放器首次启动和命令行测速默认使用仓库自带的海思 HiSi H.265 解码器，也可手动选择之前版本的 FFmpeg 软件解码器。支持 Windows x64 和 8/10 位 YUV 4:2:0。输入为 Annex B 格式的 H.265 / HEVC 裸码流。源文件会整体读入内存。MP4、MKV 等容器需先提取视频流。

[本机测速与历史版本比较](BENCHMARK.md)

## 播放器

双击 `build-release/player.exe`，点“选择文件”或把视频拖进窗口。也可以在命令行执行 `.\build-release\player.exe -i .\test.h265`。原来的 `msvcexplme.exe -i 文件名` 仍可用。

| 操作 | 快捷键或鼠标 |
| --- | --- |
| 切换解码器 | 顶部点击“海思”或“FFmpeg”，也可按 D |
| 打开或更换文件 | Ctrl+O、拖放 |
| 播放、暂停、播完重播 | 空格 |
| 停止并回到首帧 | S |
| 跳到指定位置 | 点击或拖动进度条，松开后从最近的独立关键帧解到目标帧 |
| 后退、前进 5 秒 | 左、右方向键 |
| 播放帧率 | 点击底部帧率选择框或按 R，选择“固定帧率”或“码流帧率” |
| 调速 | − 和 +，范围 0.25× 到 4×。点击倍速数字或按 0 恢复原速 |
| 显示或收起媒体信息 | I |
| 切换全屏 | 双击画面、F 或 F11，Esc 退出 |

首次启动使用**海思、固定 25 fps**。播放器会在选择改变时将解码器、帧率模式和手动设定的帧率保存到 `%LOCALAPPDATA%\HiSiHevcPlayer\settings.ini`，下次启动自动恢复。选择码流模式后，每个文件都会重新读取帧率。如果保存的 FFmpeg 运行库不可用，本次启动会使用海思。关闭播放器后删除此设置文件可恢复初始设置。

切换解码器时会重新解码到当前位置，保留播放或暂停状态和倍速。按 I 可查看当前画面使用的解码器、版本号、分辨率、帧率和解码统计。

### 播放帧率

- **固定帧率** 默认 25 fps。点击预设值可直接切换，也可以用选择框内的 − / + 在 1 到 240 fps 之间逐帧调整。23.976、29.97 和 59.94 使用分母为 1001 的精确帧率。
- **码流帧率** 自动使用 H.265 参数集中的有效帧率。优先读取 SPS 的 VUI 时间信息，其次读取 VPS。没有有效值时，媒体信息显示码流帧率“未知”，播放器按 25 fps 播放。切回固定模式时保留之前的手动值。

打开选择框后，按 ↑ 选择固定模式，按 ↓ 选择码流模式，按 ← / → 微调固定值，按 Esc 收起。切换时保留当前帧、播放状态和倍速，并按所选帧率重新计算时长、进度条时间和前后 5 秒的跳转距离。倍速单独生效，例如 25 fps 在 2× 下每秒推进 50 帧。换文件时沿用所选模式，重启后倍速恢复为 1×。

播放器按显示顺序解码，最多预存三张转色后的画面。信息栏的“本次解码”统计从打开文件、跳转或切换解码器时所用的关键帧到当前画面，含定位时解出的过渡帧。耗时统计解码调用时间，扣除转色和等待。批量测速请使用 `decoder.exe`。

## 构建和验证

在装有 CMake 3.28+ 和 MinGW-w64 的 PowerShell 中执行。

```powershell
cmake --preset mingw-release -DWITH_FFMPEG=ON
cmake --build --preset mingw-release -j 4
ctest --test-dir build-release --output-on-failure
.\build-release\player.exe
.\build-release\decoder.exe --version
.\build-release\decoder.exe --decoder hisi -i .\test.h265 --repeat 5
.\build-release\decoder.exe --decoder ffmpeg -i .\test.h265 --repeat 5
```

### 海思 SDK

默认目录为 `Windows/10bit_version`。程序通过 `SS_H265D_GetVersion` 读取运行库版本，仓库内的 Windows x64 DLL 返回 `H265Dec 3.0.0.3 (2025-4-2)`。取得新版兼容 SDK 后，可在配置命令中添加 `-DHISI_SDK=D:/HiSi/10bit_version`，使用同一套 `include` 头文件和 `Library/x64/dll` 下的 `SS_H265dec_Win64D.lib` 与 `.dll`。重新构建后运行 `decoder.exe --version` 并执行上述测试。原始 `main.c`、`convert_rgb.*` 和纯海思版本的 Git 标签 `最高效的解码器` 均保留。

### 可选的 FFmpeg

首次启用时，CMake 下载固定版本的 Windows x64 LGPL 共享库，并校验 SHA-256。离线配置可添加 `-DFFMPEG_ROOT=D:/ffmpeg`，指向包含 `include`、`bin` 的共享库开发包。部署时保留 exe 同目录的 DLL 和 `ffmpeg` 子目录。只有选中 FFmpeg 时才会加载它，缺少该目录时仍可使用海思。

只构建海思版可在配置时改用 `-DWITH_FFMPEG=OFF`，无需下载 FFmpeg，播放器会隐藏切换按钮。

## 测速

| 选项 | 用途 |
| --- | --- |
| `-i 路径` | 打开裸码流，支持中文路径 |
| `--decoder hisi` 或 `--decoder ffmpeg` | 选择解码器，默认海思 |
| `--version` | 输出所选解码库的版本并退出 |
| `--repeat 5` | 文件读入一次，解码五次，报告中位数 |
| `--jobs N` | 同时解码 N 个独立图像组，上限为可独立解码的分组数 |
| `--threads N` | 海思用 1 或 2 选择单线程或多线程。FFmpeg 支持 1 到 32 个帧线程。单独指定时只启用一个通道 |
| `--verify` | 额外与所选解码器的连续单线程输出逐帧比对 Y、U、V 有效像素 CRC32C，校验耗时独立于测速 |

`frames` 只统计解码器实际输出的图像。程序在末尾排空重排缓冲区，遇到解码错误、缺帧或校验不符时返回非零。帧号按显示顺序计算。只有同时包含 VPS、SPS、PPS 和 IDR 的位置才作为独立分组起点。全 IDR 码流上观察到海思 SDK 重建通道会改变部分输出像素，因此海思模式对这类文件保持单通道连续解码。拖动或切回海思时会从头解码至指定帧，较长的文件可能需要等待。FFmpeg 可从具备完整参数集的 IDR 直接定位。

`decode_ms` 包括解码器创建、提交、排空和回收。它不包含文件读取和建索引（`read_index_ms`），也不含转色、显示和等待。两部分相加为 `total_ms`。吞吐率 `fps` 按实际帧数除以解码秒数计算，`source_fps` 是码流声明的播放帧率，缺失时显示 unknown。
