# 分支说明

主线 `main` 是“H.265 裸流解码 + OpenCV 实时显示”的可编译版本，生效实现为
`convert_rgb.cpp`（解码与显示分线程 + 队列丢帧 + 帧率对齐 + 最后一帧保持）。

仓库里另外三个 `convert_rgb_*.cpp` 是同一目标的历史迭代版本，分别放在独立分支上，
便于对比与回退。每个分支的 `convert_rgb.cpp` 就是该变体，`CMakeLists.txt` 无需改动。

| 分支 | 来源文件 | 特点 |
| --- | --- | --- |
| `main` | —— | 当前版本：Display 线程 + 有界队列 + 丢帧统计 + 目标帧率对齐 + 保持最后一帧 |
| `variant/single-thread` | `convert_rgb_danxiancheng.cpp` | 单线程逐像素转换，带 0~255 边界裁剪，复用 Mat 减少分配 |
| `variant/opencv` | `convert_rgb_opencv.cpp` | `cvtColor(COLOR_YCrCb2BGR)` + 按屏幕等比缩放，每帧同步 `imshow` |
| `variant/mt-200fps` | `convert_rgb_200fps.cpp` | 早期多线程版：队列深度 5、8 像素展开、8bit 检查 |

## 使用方式

```powershell
git switch variant/opencv         # 切到某个变体
cmake -S . -B build               # 配置（依赖 OpenCV 与 SS_H265dec SDK）
cmake --build build
.\build\msvcexplme.exe -i test.h265
```

切回主线：`git switch main`。

## 两点约定

1. 变体分支上，原文件名（如 `convert_rgb_opencv.cpp`）已 `git mv` 成 `convert_rgb.cpp`，
   因此一个分支里只有一个生效实现；原始文件仍可从父提交取回：
   `git show variant/opencv~1:convert_rgb_opencv.cpp`。
2. `convert_rgb.h` 统一声明 10 个参数（含 `double fps`，帧率来自 VPS 的
   `uiVpsTimeScale / uiVpsNumUnitsInTick`），而三个历史变体原本只有 9 个参数，
   分支里只补了 `double fps` 形参（变体内部不使用），其余逻辑保持原样。
