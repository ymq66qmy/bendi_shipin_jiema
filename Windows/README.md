# Windows x64 解码库

播放器和命令行测速工具共用一套海思 SDK。构建只链接一份 `SS_H265dec_Win64D.lib`。该版本支持 8 位和 10 位 H.265。

## 海思 H.265

[下载项目 ZIP](https://github.com/ymq66qmy/bendi_shipin_jiema/archive/refs/heads/main.zip) 或克隆仓库后保留 `Windows/10bit_version/` 目录结构。单独下载时可在下表链接的文件页点击 **Download raw file**。

| 文件 | 用途 |
| --- | --- |
| [SS_H265dec_Win64D.lib](10bit_version/Library/x64/dll/SS_H265dec_Win64D.lib) | 编译时链接的 x64 导入库，无需随程序发布 |
| [SS_H265dec_Win64D.dll](10bit_version/Library/x64/dll/SS_H265dec_Win64D.dll) | 运行库，CMake 自动复制到程序目录 |
| [ss_h265dec_api.h](10bit_version/include/ss_h265dec_api.h)、[ss_video_typedef.h](10bit_version/include/ss_video_typedef.h) | 与库配套的接口及数据类型声明 |

在项目根目录执行下列命令可离线构建纯海思版。默认 DLL 通过 `SS_H265D_GetVersion` 报告版本 `H265Dec 3.0.0.3 (2025-4-2)`。

```powershell
cmake --fresh --preset mingw-release -DWITH_FFMPEG=OFF
cmake --build --preset mingw-release -j 4
.\build-release\decoder.exe --version
```

## FFmpeg H.264 和 H.265

播放器通过 `LoadLibraryExW` 和 `GetProcAddress` 按需加载 FFmpeg，无需链接 FFmpeg 导入库。首次启用时 CMake 下载固定版本并校验 SHA-256。CMake 把 `avcodec-62.dll`、`avutil-60.dll`、`swresample-6.dll` 和许可文件复制到程序旁的 `ffmpeg/` 子目录。

这些文件取自 [FFmpeg-Builds Windows x64 LGPL 共享库发行包](https://github.com/FFmpeg-Builds/FFmpeg-Builds/releases/download/autobuild-2026-12-27-12-42/ffmpeg-n8.1.4-49-gaa9f7a5289-win64-lgpl-shared-8.1.zip)，版本 `n8.1.4-49-gaa9f7a5289`。原始压缩包 SHA-256 为 `aa0866a71d5569ad691dd35e5cbd1bf593ac4426309e103c37f980ecb066818c`。

[发行包许可文件](ffmpeg/LICENSE.txt) · [对应的 FFmpeg 源代码](https://github.com/FFmpeg/FFmpeg/tree/aa9f7a5289) · [构建项目和发布记录](https://github.com/FFmpeg-Builds/FFmpeg-Builds/releases/tag/autobuild-2026-12-27-12-42)

若自动下载失败，请从上述发行包链接下载 ZIP，校验后解压。找到直接包含 `bin/` 和 `include/` 的目录，假设该目录是 `D:\ffmpeg`，在项目根目录执行以下命令。

```powershell
cmake --fresh --preset mingw-release -DWITH_FFMPEG=ON -DFFMPEG_ROOT=D:/ffmpeg
cmake --build --preset mingw-release -j 4
.\build-release\decoder.exe --decoder ffmpeg --version
```
