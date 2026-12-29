# 分支说明

当前播放器与命令行工具在 `main` 分支，按 [README](README.md) 构建。根目录的 `main.c`、`convert_rgb.cpp` 和 `convert_rgb.h` 保留了早期 OpenCV 实现，当前构建使用 `src/` 目录下的 C++ 源码。

| 分支 | 特点 | 来源（原始文件名） |
| --- | --- | --- |
| `main` | Windows 播放器、海思与 FFmpeg 解码、GPU 与混合解码、测速工具 | `src/player.cpp`、`src/benchmark.cpp` |
| `网络推流的解码器` | TCP / UDP 持续采集、HVS2 / HVS1 解析、断线恢复与实时解码、配套推流工具 | [接入说明](docs/network.md) |
| `variant/single-thread` | 单线程逐像素转换，带 0~255 裁剪，复用 Mat 减少分配 | `convert_rgb_danxiancheng.cpp` |
| `variant/opencv` | `cvtColor(COLOR_YCrCb2BGR)` + 按屏幕等比缩放，每帧同步 `imshow` | `convert_rgb_opencv.cpp` |
| `variant/mt-200fps` | 早期多线程：队列深度 5、8 像素展开、8bit 检查 | `convert_rgb_200fps.cpp` |

标签 `最高效的解码器` 指向纯海思版本 `4dc6162`。三个 `variant/` 分支都使用 `convert_rgb.cpp` 和 `convert_rgb.h`，历史显示接口有 10 个参数，第 9 个为 `double fps`。编译这些分支需要能被 CMake 找到的 OpenCV 开发包。

## 原始文件在哪

三个变体的原始文件（原来的文件名、9 参数版本）不再出现在任何分支的工作区，
集中保存在归档提交（标签 `archive/prototypes`，即初始导入提交）里：

```powershell
git show archive/prototypes:convert_rgb_danxiancheng.cpp
git show archive/prototypes:convert_rgb_opencv.cpp
git show archive/prototypes:convert_rgb_200fps.cpp
```

## 构建历史分支

旧分支只保留代码。先在 `main` 下载 `test.h265` 并将它复制到仓库外，再切换分支。下例使用仓库上级目录中的副本。

```powershell
git switch variant/opencv
cmake --preset mingw          # 首次配置，或删掉 build/ 之后执行一次
cmake --build --preset mingw
.\build\msvcexplme.exe -i ..\test.h265

git switch main
git diff main variant/opencv -- convert_rgb.cpp   # 与当前实现的差异
git log --all --graph --oneline --decorate
```

预设使用 MinGW Makefiles。将 `gcc`、`g++` 和 `mingw32-make` 加入 PATH。若升级工具链后 CMake 缓存仍指向旧编译器，可用 `cmake --fresh --preset mingw` 重新配置。

## 说明

变体分支从早期主线分出，各自替换了 `convert_rgb.cpp`。函数签名补充了 `double fps` 参数，以便与当时的 `convert_rgb.h` 保持一致。

注意：`main` 分支后来在 `convert_rgb.h` 中补充了 `cleanup_yuv / close_yuv_window / is_yuv_window_open /
set_fallback_fps / print_frame_stat / reset_frame_stat` 的声明（`main.c` 退出前必须调用 `cleanup_yuv()`，
否则显示线程随静态对象析构会 `std::terminate`）。把 `main` 的 `main.c` 合到变体分支时需要同步这个头文件。
