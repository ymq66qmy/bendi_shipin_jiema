# Windows 解码库

本项目面向 Windows x64。使用 [Release 构建命令](../README.md#构建和验证) 编译。海思 SDK 随仓库提供。FFmpeg 运行库首次配置时自动下载，也可通过 `FFMPEG_ROOT` 指定本地开发包。系统图形接口和对应的链接库由 Windows 开发工具链提供。

## 下载与使用

执行 `git clone https://github.com/ymq66qmy/bendi_shipin_jiema.git` 或下载 [main 分支源码包](https://github.com/ymq66qmy/bendi_shipin_jiema/archive/refs/heads/main.zip) 并解压。保留 `Windows/` 下的目录结构即可使用全部 11 个 `.lib` 文件。下表也提供逐文件入口，在 GitHub 文件页点击 **Download raw file** 即可下载。

| 库文件 | 10 位 SDK | 8 位 SDK |
| --- | --- | --- |
| `SS_H265dec_Win64D.lib` | [x64 动态链接](10bit_version/Library/x64/dll/SS_H265dec_Win64D.lib) | [x64 动态链接](8bit_version/Library/x64/dll/SS_H265dec_Win64D.lib) |
| `SS_H265dec_Win64.lib` | [x64 静态链接](10bit_version/Library/x64/lib/SS_H265dec_Win64.lib) | [x64 静态链接](8bit_version/Library/x64/lib/SS_H265dec_Win64.lib) |
| `SS_H265dec_Win32D.lib` | [Win32 动态链接](10bit_version/Library/Win32/dll/SS_H265dec_Win32D.lib) | [Win32 动态链接](8bit_version/Library/Win32/dll/SS_H265dec_Win32D.lib) |
| `SS_H265dec_Win32.lib` | [Win32 静态链接](10bit_version/Library/Win32/lib/SS_H265dec_Win32.lib) | [Win32 静态链接](8bit_version/Library/Win32/lib/SS_H265dec_Win32.lib) |

FFmpeg 的三个 x64 导入库为 [avcodec.lib](ffmpeg/lib/avcodec.lib)、[avutil.lib](ffmpeg/lib/avutil.lib) 和 [swresample.lib](ffmpeg/lib/swresample.lib)。若自动下载失败，请从下方发行包链接下载 ZIP，校验后解压，找到直接包含 `bin/`、`lib/`、`include/` 的目录。假设该目录是 `D:\ffmpeg`，在项目根目录运行以下命令。

```powershell
cmake --fresh --preset mingw-release -DWITH_FFMPEG=ON -DFFMPEG_ROOT=D:/ffmpeg
cmake --build --preset mingw-release -j 4
.\build-release\decoder.exe --decoder hisi --version
.\build-release\decoder.exe --decoder ffmpeg --version
```

## 海思 H.265

| 目录 | 作用 |
| --- | --- |
| [10 位 SDK](10bit_version/) | 默认使用，支持 8 位和 10 位 H.265 |
| [8 位 SDK](8bit_version/) | 保留原有 SDK，供兼容性测试 |

两个 SDK 都保留了 `include/`、`sample/` 和 `Library/`。当前构建链接 [SS_H265dec_Win64D.lib](10bit_version/Library/x64/dll/SS_H265dec_Win64D.lib)，运行时将同目录的 `SS_H265dec_Win64D.dll` 放在程序旁。仓库还保留了两个版本各自的 Win32、x64 导入库和静态库。默认的 x64 DLL 通过 `SS_H265D_GetVersion` 报告版本 `H265Dec 3.0.0.3 (2025-4-2)`。

## FFmpeg H.264 和 H.265

| 目录 | 内容 |
| --- | --- |
| [include](ffmpeg/include/) | libavcodec、libavutil、libswresample 的头文件 |
| [lib](ffmpeg/lib/) | 对应的 Windows 导入库 `.lib` 和 MinGW 导入库 `.dll.a` |
| 开发包的 `bin/`（构建时获取） | avcodec-62.dll、avutil-60.dll、swresample-6.dll |

播放器通过 `LoadLibraryExW` 和 `GetProcAddress` 按需加载 FFmpeg，编译播放器时无需链接 FFmpeg 的导入库。CMake 会把三个 DLL 和许可文件复制到运行目录的 `ffmpeg/` 子目录。导入库可供需要直接链接的工程使用。单独构建海思版可指定 `-DWITH_FFMPEG=OFF`。

这些文件取自 [FFmpeg-Builds Windows x64 LGPL 共享库发行包](https://github.com/FFmpeg-Builds/FFmpeg-Builds/releases/download/autobuild-2026-12-27-12-42/ffmpeg-n8.1.4-49-gaa9f7a5289-win64-lgpl-shared-8.1.zip)，版本 `n8.1.4-49-gaa9f7a5289`。原始压缩包 SHA-256 为 `aa0866a71d5569ad691dd35e5cbd1bf593ac4426309e103c37f980ecb066818c`。

[发行包许可文件](ffmpeg/LICENSE.txt) · [对应的 FFmpeg 源代码](https://github.com/FFmpeg/FFmpeg/tree/aa9f7a5289) · [构建项目和发布记录](https://github.com/FFmpeg-Builds/FFmpeg-Builds/releases/tag/autobuild-2026-12-27-12-42)
