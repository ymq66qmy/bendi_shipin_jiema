# H.264 / H.265 / AV1 本地播放与 TCP / UDP 网口采集

`网络推流的解码器` 分支提供 Windows x64 视频播放器、配套推流工具和命令行解码测速工具。首次使用请先按[构建和验证](#构建和验证)生成可执行文件。

播放器按内容自动识别 H.264 / AVC、H.265 / HEVC 和 AV1，支持 8/10 位 YUV 4:2:0。可以打开或拖入 AV1 的 AV01 IVF（`.ivf`）、带长度的低开销 OBU（`.obu`、`.av1`），以及 Annex B 格式的 `.h264`、`.avc`、`.264`、`.h265`、`.hevc`、`.265` 文件。源文件会整体读入内存。MP4、MKV 等容器需先提取视频流。

海思 SDK 只支持 H.265。首选海思时打开 H.264 或 AV1，播放器会临时切换到 FFmpeg CPU，将海思选项置灰，按 D 也会跳过它。下次打开 H.265 会恢复海思。如果手动选择其他解码器，播放器会记住新选择。H.264 硬件解码需要显卡报告 D3D11 H.264 8 位支持，10 位 H.264 使用 FFmpeg CPU。AV1 软件解码优先使用 dav1d，硬件解码使用 FFmpeg 原生 AV1 和 D3D11VA Profile 0。带胶片颗粒的 AV1 序列在播放器中使用 CPU，以保持像素一致。纯海思构建只支持 H.265。

## 项目说明

- [协议层维护与 StreamLab 编译、联调指南](docs/协议层与附属推流代码.md) · [附属推流代码.zip](附属推流代码.zip)（独立 Windows 工程，含图形界面、命令行与回环测试）
- [采集、协议、帧缓存、恢复、解码和显示的接口及扩展方法](docs/pipeline.md)
- [性能测试与历史版本比较](BENCHMARK.md) · [分支、标签与旧版代码](BRANCHES.md)
- [海思与 FFmpeg 解码库、运行文件及版本来源](Windows/README.md)
- [网口设置、断线恢复、HVS2 / HVS1 帧格式与回环测试](docs/network.md)
- [1080p、1440p、2160p 单路和 16 路解码测试](docs/multistream.md)
- [720p 播放器测速复查](docs/test-720p-speed.md) · [持续解码时的 CPU 功耗和频率](docs/test-720p-power.md)

## 播放器

本机已编译的程序保存在 `dist/network/`，可直接打开 `dist/network/player.exe`。从源码构建的程序在 `build-release/`，下文命令以此为例。点“打开文件”或把视频拖进窗口。也可以在命令行执行 `.\build-release\player.exe -i .\测试视频\test.h265`。原来的 `msvcexplme.exe -i 文件名` 仍可用。

| 操作 | 快捷键或鼠标 |
| --- | --- |
| 切换解码方式 | 点击顶部的解码方式下拉框，或按 D 在可用方式间轮换 |
| 打开或更换文件 | Ctrl+O、拖放 |
| 开始或停止网口采集 | 顶部“网口采集”或 Ctrl+N，按 S 退出采集模式 |
| 保存网口数据 | 采集前勾选“原始数据”和“纯码流”，也可在采集中分别启停。点“目录”查看文件 |
| 回放原始数据 | Ctrl+O 选择 .vraw 或拖入文件。点“重新播放”从头回放，按 S 退出 |
| 播放、暂停、播完重播 | 空格 |
| 停止并回到首帧 | S |
| 跳到指定位置 | 点击或拖动进度条，松开后从最近的独立关键帧解到目标帧 |
| 后退、前进 5 秒 | 左、右方向键 |
| 播放帧率 | 点击底部帧率选择框或按 R，选择“固定帧率”或“码流帧率” |
| 调速 | − 和 +，范围 0.25× 到 4×。点击倍速数字或按 0 恢复原速 |
| 显示或收起媒体信息 | I |
| 切换全屏 | 双击画面、F 或 F11，Esc 退出 |

首次启动使用**海思、固定 25 fps**。播放器会在选择改变时将解码器、帧率模式和手动设定的帧率保存到 `%LOCALAPPDATA%\HiSiHevcPlayer\settings.ini`，下次启动自动恢复。选择码流模式后，每个文件都会重新读取帧率。如果保存的 FFmpeg 运行库不可用，本次启动会使用海思。关闭播放器后删除此设置文件可恢复初始设置。

### 网口采集

需要排错时，可[同时保存原始数据和纯码流](docs/network.md#保存和回放)。原始文件按接收顺序回放，使用实时采集的协议解析器。纯码流可在本地播放器中定位、逐段查看和切换解码器。

1. 打开 `build-release/player.exe`，点 **网口采集**。选 TCP 或 UDP，本机测试保留 `127.0.0.1` 和端口 `9000`，点 **开始采集**。
2. 看到“正在监听”后，在仓库根目录执行与接收端匹配的一条命令。每次只显示一路。推流结束或中断后保持监听，可直接再次推流。点“停止采集”或按 S 释放端口。

```powershell
.\build-release\stream_send.exe --tcp --retry 5 -i .\测试视频\UVG-60fps\UVG-1080p60.h265
.\build-release\stream_send.exe --udp -i .\测试视频\UVG-60fps\UVG-1080p60.h264
```

没有扩展样片时可用仓库内的 `-i .\测试视频\test.h265`。跨机推流时，播放器填写接收机网卡的 IPv4 地址，发送命令加 `--host 接收机IPv4 --port 9000`。默认 [HVS2 协议](docs/network.md) 包含会话号、帧间隔和整帧 CRC32，接收端也兼容 HVS1。其他设备接入时需按协议封装。

数据停顿时保留上一帧。重连、缺帧或解码出错后自动寻找带参数集的独立 IDR。缓存积压时优先减少预览转色，仍跟不上时跳至较新的独立帧。媒体信息中可查看缓存占用、中断次数、缓存丢弃和跳过预览的帧数。

### 解码方式

| 选项 | 运行位置 | 如何选择 |
| --- | --- | --- |
| 海思 H.265 | CPU | 默认海思 Windows SDK，多线程解码 |
| FFmpeg AVC / HEVC | CPU | FFmpeg 根据处理器能力选择优化代码，Intel 和 AMD 共用此项 |
| FFmpeg 无加速 | CPU | 单路、单线程，关闭 FFmpeg 运行时选择的 SIMD 优化，供对比测试 |
| FFmpeg GPU | 核显或独显的视频解码单元 | 按实际设备型号、编码和位深支持情况选择 |
| CPU + GPU | FFmpeg CPU 自动优化与一块或多块 GPU | 分配独立画面组，按原始帧序播放 |
| 多 GPU | 所选显卡各开一个 D3D11VA 会话 | 每块显卡独立解码领取的画面组 |

“无加速”对解码和满速测速都生效。它不创建 GPU 设备，使用 [av_force_cpu_flags(0)](https://ffmpeg.org/doxygen/trunk/cpu_8h.html) 禁用 FFmpeg 的 CPU 特性自动选择。离开此模式后恢复自动检测。编译器的基础优化和播放器的画面转换保持不变。

GPU 模式通过 [FFmpeg D3D11VA](https://ffmpeg.org/ffmpeg.html#Advanced-Video-options) 使用 Windows 的视频解码接口。Intel、AMD、NVIDIA 的设备共用此入口。集成显卡也列在 GPU 组。可用性取决于显卡和驱动通过 [D3D11 视频解码能力查询](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-id3d11videodevice-checkvideodecoderformat) 报告的格式及实际码流。装好新显卡和驱动后重新启动播放器即可检测。

“GPU 与混合加速”按实际设备列出单卡以及可用的组合。两块兼容显卡会列出 GPU 0、GPU 1、CPU + GPU 0、CPU + GPU 1、GPU 0 + 1、CPU + GPU 0 + 1。用滚轮查看更多，重新打开菜单会定位到上次选择。超过 10 块支持 HEVC 的显卡时，菜单只列单卡、双卡和全部显卡，命令行仍可任意组合。

并行的基本单位是自带参数集并从 IDR 开始的独立画面组。每组只交给一个解码器。播放时 CPU 和每个 GPU 各用一个通道，后完成的早期画面会先交给播放器，后续画面在各自通道内等待。满速测试时 CPU 可使用多个通道。若整个文件可独立解码的组数少于所选设备数（含 CPU），对应组合置灰。拖到片尾剩余组数很少时，只启动需要的通道。海思保留独立模式，在 `record.h265` 上两套库的输出有像素差异，混合模式统一使用 FFmpeg。

播放器按设备标识保存选择。已选显卡移除时会使用 FFmpeg CPU。若显卡不支持当前视频的位深，对应选项会置灰。播放中硬解失败会提示并切换到 FFmpeg CPU，保留此前保存的显卡选择。切换解码方式时保留当前位置、播放状态和倍速。按 I 查看实际解码方式、库版本和媒体参数。

### 播放帧率

- **固定帧率** 默认 25 fps。点击预设值可直接切换，也可以用选择框内的 − / + 在 1 到 240 fps 之间逐帧调整。23.976、29.97 和 59.94 使用分母为 1001 的精确帧率。
- **码流帧率** 使用码流中的有效帧率。AV1 IVF 读取文件头的速率比，裸 OBU 无文件时间基时按手动设置或默认值播放。H.265 优先读取 SPS 的 VUI 时间信息，其次读取 VPS。没有有效值时，媒体信息显示码流帧率“未知”，播放器按 25 fps 播放。切回固定模式时保留之前的手动值。

打开选择框后，按 ↑ 选择固定模式，按 ↓ 选择码流模式，按 ← / → 微调固定值，按 Esc 收起。切换时保留当前帧、播放状态和倍速，并按所选帧率重新计算时长、进度条时间和前后 5 秒的跳转距离。倍速单独生效，例如 25 fps 在 2× 下每秒推进 50 帧。换文件时沿用所选模式，重启后倍速恢复为 1×。

### 解码速度

要查看系统一秒能解多少帧，按 I 打开媒体信息，点击“本次解码”右侧的 **满速测 1 秒**。画面会短暂停留，测完回到原帧并恢复之前的播放或暂停状态。切换解码器或文件后可重新测速。

- **满速实测** 统计所选解码器在一秒内实际输出的帧数。程序从当前文件开头读取已缓存的码流，使用与 `decoder.exe` 相同的自动并行策略，计入解码器初始化，跳过转色、显示和播放限速。提前解完整段时从头循环，结果可以超过文件总帧数。测速结束后的定位时间单独计算。测试结果受视频内容和系统负载影响。
- **本次累计** 从本次解码起点统计到当前显示帧。打开文件、切换解码器、拖动定位或测速后恢复都会从相应关键帧重新计数，包含定位时解出的过渡帧。“当前帧”是画面在整个文件中的位置，因此它和累计解码帧数可能不同。
- **上一秒** 每满一秒独立统计该秒内解码器输出的帧数和对应的调用耗时，包含预解码的帧。暂停时保留上次结果，继续播放时重新计时。没有有效样本时显示“—”。

帧/s 和 fps 都表示每秒多少帧。播放统计中两列的估算速度均按 `解码帧数 × 1000 ÷ 调用耗时（ms）` 计算，使用未取整的时间。调用耗时剔除了画面转换和队列等待。FFmpeg 等多线程解码器可能在等待期间继续处理后续帧，这部分工作未计入调用耗时，折算出的速度可能远高于满速实测。评估系统解码能力请看“满速实测”，比较整个文件的多轮吞吐量可用 `decoder.exe`。

GPU 测速为每块选中的显卡创建一个 D3D11VA 会话，计入设备创建、硬件解码、画面回传和 NV12 / P010 拆分为 YUV 三平面的时间。混合模式的“CPU / GPU”显示该秒内两方实际完成的帧数，相加得到满速实测。设备启动、显存回传和处理器运行频率都会影响结果，混合模式不一定最快。

命令行的 `--decoder gpu --gpu-sessions 2` 可让每块选中的显卡用两个 D3D11VA 会话并行处理独立 IDR 组，最多支持四个会话。实际并行数受样片的独立组数量限制。加上 `--gpu-resident` 可以测量保留帧在显存中的解码吞吐量。计时包含设备初始化和视频队列完成等待。搭配 `--verify` 时，计时结束后另行回传画面并逐帧校验。

对于以完整 IDR 组开头的 FFmpeg 码流，满速测试可在同一批解码器上连续循环，空闲通道直接领取下一组，无需在每轮末尾等待其他通道。只统计一秒截止前已输出的画面。普通播放和命令行整片测速仍在文件结尾排空解码器。

## 构建和验证

在 Windows x64 上安装 CMake 3.28+ 和 MinGW-w64，确保 PowerShell 可以找到 `g++` 和 `mingw32-make`。在仓库根目录执行下列命令。GPU 与混合模式需要兼容的硬件和驱动。

```powershell
cmake --preset mingw-release -DWITH_FFMPEG=ON
cmake --build --preset mingw-release -j 4
ctest --test-dir build-release --output-on-failure
.\build-release\player.exe
.\build-release\decoder.exe --version
.\build-release\decoder.exe --decoder hisi -i .\测试视频\test.h265 --repeat 5
.\build-release\decoder.exe --decoder ffmpeg -i .\测试视频\test.h265 --repeat 5
.\build-release\decoder.exe --decoder ffmpeg-plain -i .\测试视频\test.h265 --verify
.\build-release\decoder.exe --list-gpus
.\build-release\decoder.exe --decoder gpu -i .\测试视频\test.h265 --verify
.\build-release\decoder.exe --decoder hybrid --adapter 0 -i .\测试视频\test.h265 --verify
```

### 测试视频与运行文件

仓库提供 [test.h265](测试视频/test.h265)，分辨率 1280×720，共 1648 帧，文件大小 17,187,825 字节。历史分支的测试也可以使用这份样片。

另有一个由测试图案生成的 12 帧 AV1 小样片 `测试视频/av1-sample.obu`，用于 CPU、GPU、断流恢复和协议替换测试。[AV1 样片和运行命令](docs/network.md#av1-样片)。其余视频只保存在测试机。在 `测试视频/` 下放入 `record.h265`、`bigbuckbunny_480x272.h265`、`111.h265` 和 `avc-sample.264` 后重新配置 CMake，可运行额外的分辨率、异常输入与 H.264 测试。`测试视频/` 中的扩展样片用于性能评估。

独立运行时将 `player.exe`、`stream_send.exe`、`decoder.exe`、同目录下的 DLL 和 `ffmpeg/` 一起复制到同一目录，例如 `dist/network/`。发布目录和构建缓存均不随源码分发。

### 海思 SDK

默认目录为 `Windows/10bit_version`。程序通过 `SS_H265D_GetVersion` 读取运行库版本，仓库内的 Windows x64 DLL 返回 `H265Dec 3.0.0.3 (2025-4-2)`。取得新版兼容 SDK 后，可在配置命令中添加 `-DHISI_SDK=D:/HiSi/10bit_version`，使用同一套 `include` 头文件和 `Library/x64/dll` 下的 `SS_H265dec_Win64D.lib` 与 `.dll`。重新构建后运行 `decoder.exe --version` 并执行上述测试。原始 `main.c`、`convert_rgb.*` 和纯海思版本的 Git 标签 `最高效的解码器` 均保留。

### 可选的 FFmpeg

首次启用 FFmpeg 时，CMake 自动下载并校验固定版本的共享库开发包，只解压所需的头文件、DLL 和许可到 `build-ffmpeg/`。自备开发包可用 `-DFFMPEG_ROOT=D:/ffmpeg` 指向含 `include` 和 `bin` 的目录，也可将开发包放在 `Windows/ffmpeg/` 后运行 `cmake --fresh --preset mingw-release`。FFmpeg 按需加载，无需链接额外的 `.lib` 文件。程序目录缺少 `ffmpeg/` 时仍可使用海思。

只构建海思版可在配置时改用 `-DWITH_FFMPEG=OFF`，无需下载 FFmpeg，播放器会隐藏切换按钮。

## 测速

| 选项 | 用途 |
| --- | --- |
| `-i 路径` | 打开裸码流，支持中文路径 |
| 省略 `--decoder` | H.264、AV1 自动使用 FFmpeg CPU，H.265 默认使用海思。对 H.264、AV1 显式指定 `--decoder hisi` 会报错 |
| `--decoder hisi`、`--decoder ffmpeg`、`--decoder ffmpeg-plain`、`--decoder gpu` | 分别选择海思 CPU、FFmpeg CPU 自动优化、FFmpeg 无加速、FFmpeg D3D11VA |
| `--decoder hybrid` | FFmpeg CPU + GPU，报告每轮 CPU、GPU 各自完成的帧数和整片耗时 |
| `--list-gpus` | 显示适配器编号、型号及 AVC、HEVC Main / Main 10 支持情况 |
| `--adapter 0` | 在 gpu 或 hybrid 模式中指定设备编号。多卡可重复传入，如 `--adapter 0 --adapter 1`。省略时按位深自动选首个兼容设备。硬解失败时命令行返回非零 |
| `--version` | 输出所选解码库的版本并退出 |
| `--repeat 5` | 文件读入一次，解码五次，报告中位数 |
| `--jobs N` | 同时解码 N 个独立图像组，上限为可独立解码的分组数 |
| `--threads N` | 海思用 1 或 2 选择单线程或多线程。FFmpeg CPU 自动优化支持 1 到 32 个帧线程。单独指定时只启用一个通道。无加速模式固定为单路单线程，GPU 和混合模式自动分配通道 |
| `--verify` | 逐帧比对 Y、U、V 有效像素 CRC32C。FFmpeg 各模式以 FFmpeg CPU 自动优化单线程为参考，海思以海思单线程为参考。校验耗时独立于测速 |

`frames` 只统计解码器实际输出的图像。程序在末尾排空重排缓冲区，遇到解码错误、缺帧或校验不符时返回非零。帧号按显示顺序计算。只有同时包含 VPS、SPS、PPS 和 IDR 的位置才作为独立分组起点。全 IDR 码流上观察到海思 SDK 重建通道会改变部分输出像素，因此海思模式对这类文件保持单通道连续解码。拖动或切回海思时会从头解码至指定帧，较长的文件可能需要等待。FFmpeg 可从具备完整参数集的 IDR 直接定位。

`decode_ms` 包括解码器创建、提交、排空和回收。它不包含文件读取和建索引（`read_index_ms`），也不含转色、显示和等待。两部分相加为 `total_ms`。吞吐率 `fps` 按实际帧数除以解码秒数计算，`source_fps` 是码流声明的播放帧率，缺失时显示 unknown。
