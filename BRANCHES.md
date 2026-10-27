# 分支说明

**约定：任何分支上，显示实现都叫 `convert_rgb.cpp`，接口头文件都叫 `convert_rgb.h`；
版本靠分支名区分，不靠文件名区分。**

| 分支 | 特点 | 来源（原始文件名） |
| --- | --- | --- |
| `main` | 当前在用版本：显示线程 + 有界队列 + 丢帧统计 + 目标帧率对齐 + 保持最后一帧 | `convert_rgb.cpp` |
| `variant/single-thread` | 单线程逐像素转换，带 0~255 裁剪，复用 Mat 减少分配 | `convert_rgb_danxiancheng.cpp` |
| `variant/opencv` | `cvtColor(COLOR_YCrCb2BGR)` + 按屏幕等比缩放，每帧同步 `imshow` | `convert_rgb_opencv.cpp` |
| `variant/mt-200fps` | 早期多线程：队列深度 5、8 像素展开、8bit 检查 | `convert_rgb_200fps.cpp` |

每个分支都自带 `convert_rgb.h`（各分支内容一致：10 个参数，第 9 个是 `double fps`），
因此切到任意分支都能直接 `cmake` 编译，不需要再改接口。

## 原始文件在哪

三个变体的原始文件（原来的文件名、9 参数版本）不再出现在任何分支的工作区，
集中保存在归档提交（标签 `archive/prototypes`，即初始导入提交）里：

```powershell
git show archive/prototypes:convert_rgb_danxiancheng.cpp
git show archive/prototypes:convert_rgb_opencv.cpp
git show archive/prototypes:convert_rgb_200fps.cpp
```

## 使用

```powershell
git switch variant/opencv
cmake --preset mingw          # 首次配置，或删掉 build/ 之后执行一次
cmake --build --preset mingw
.\build\msvcexplme.exe -i test.h265

git switch main
git diff main variant/opencv -- convert_rgb.cpp   # 与当前实现的差异
git log --all --graph --oneline --decorate
```

> 本机没有安装 Visual Studio，直接 `cmake -S . -B build` 会默认选 NMake 生成器并报
> “CMAKE_C_COMPILER not set”，所以仓库里带了 `CMakePresets.json`
> （MinGW Makefiles + PATH 里的 gcc/g++）。
> 另外，`build/` 是本地缓存、不进仓库；如果它来自已卸载的旧 CLion（例如 2024.1），
> CMake 会报 “is not a full path to an existing compiler tool”，删掉 `build/` 重新配置即可。

## 说明

变体分支相对 `main` 只改 `convert_rgb.cpp`：函数签名补了 `double fps`（变体内部不使用），
以便与统一的 `convert_rgb.h` 保持一致；其余逻辑与原始文件逐字节相同。
