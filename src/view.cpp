#include "player.h"
#include <objidl.h>
#include <gdiplus.h>
#include <cmath>
#include <cstdio>

namespace {
using namespace Gdiplus;
using A = Action;
using S = State;
using Text = std::wstring;

const Color panel(20, 25, 34), side(23, 29, 39), border(45, 54, 68);
const Color paper(238, 244, 250), secondary(154, 169, 188), dim(88, 101, 119);
const Color accent(73, 223, 194), dark(7, 33, 34), active(31, 59, 62);

Text decimal(double value, int precision = 2) {
    wchar_t buffer[48];
    swprintf(buffer, std::size(buffer), L"%.*f", precision, value);
    return buffer;
}

Text fpsText(double fps) {
    auto s = decimal(fps, 3);
    while (s.back() == L'0') s.pop_back();
    if (s.back() == L'.') s.pop_back();
    return s;
}

Text reception(const LiveStatus &live) {
    const auto &in = live.input;
    if (live.replay) {
        if (live.finished) return live.decoded ? L"原始数据回放结束" : L"回放结束，未解出画面";
        if (!in.connected) return L"读取原始数据…";
        if (live.waitingForKey || in.waitingAfterDrop) return L"回放中，等待独立关键帧";
        return L"原始数据回放中";
    }
    if (!in.port) return L"正在启动…";
    if (in.rebinding) return L"网口不可用，正在重新监听";
    if (!in.connections) return L"正在监听";
    if (!in.connected) return in.interrupted ? L"连接中断，等待重连" : live.ended ?
        L"本次推流结束，等待下一路" : L"正在排空解码器";
    if (in.stalled) return L"数据停顿，等待恢复";
    if (in.waitingAfterDrop) return L"缓存已满，等待独立关键帧";
    if (live.waitingForKey) {
        if (live.lastError.find("requires FFmpeg") != std::string::npos ||
            live.lastError.find("FFmpeg runtime") != std::string::npos)
            return L"请检查 FFmpeg 运行库或切换码流";
        return live.lastError.empty() ? L"等待独立关键帧" : L"解码出错，等待独立关键帧";
    }
    return L"正在接收";
}

Text cpuName() {
    wchar_t name[160]{};
    DWORD bytes = sizeof(name);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                     L"ProcessorNameString", RRF_RT_REG_SZ, nullptr, name, &bytes) != ERROR_SUCCESS)
        return L"自动适配处理器";
    return name;
}

Text gpuLabel(const hevc::Backend &backend) {
    Text name = backend.mode == hevc::Backend::Hybrid ? L"CPU + GPU " : L"GPU ";
    for (size_t i = 0; i < backend.adapters.size(); ++i) {
        if (i) name += L" + ";
        name += std::to_wstring(backend.adapters[i]);
    }
    return name;
}

#ifdef WITH_FFMPEG
Text decoderLabel(hevc::Backend backend) {
    if (backend.adapters.size() > 2) return (backend.mode == hevc::Backend::Hybrid ? L"CPU + " : Text{})
        + std::to_wstring(backend.adapters.size()) + L" 块 GPU";
    if (backend.combined()) return gpuLabel(backend);
    if (backend.gpu()) return L"FFmpeg  ·  " + gpuLabel(backend);
    if (backend == hevc::Backend::FFmpegPlain) return L"FFmpeg  ·  无加速";
    return backend == hevc::Backend::HiSi ? L"海思  ·  CPU" : L"FFmpeg  ·  CPU";
}
#endif

Text clockText(double seconds) {
    int n = int(seconds);
    wchar_t buffer[48];
    if (n >= 3600) swprintf(buffer, std::size(buffer), L"%d:%02d:%02d", n / 3600, n / 60 % 60, n % 60);
    else swprintf(buffer, std::size(buffer), L"%02d:%02d", n / 60, n % 60);
    return buffer;
}

struct Canvas {
    Graphics g;
    FontFamily family{L"Microsoft YaHei UI"};
    FontFamily latin{L"Segoe UI"};
    explicit Canvas(HDC dc, double scale) : g(dc) {
        g.ScaleTransform(float(scale), float(scale));
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    }

    void label(const Text &s, Box b, int size, Color ink, StringAlignment align = StringAlignmentNear,
               bool bold = false, bool numeric = false) {
        Font font(numeric ? &latin : &family, REAL(size), bold ? FontStyleBold : FontStyleRegular, UnitPixel);
        SolidBrush brush(ink);
        StringFormat fmt;
        fmt.SetFormatFlags(StringFormatFlagsNoWrap);
        fmt.SetAlignment(align);
        fmt.SetLineAlignment(StringAlignmentCenter);
        fmt.SetTrimming(StringTrimmingEllipsisCharacter);
        g.DrawString(s.c_str(), -1, &font, RectF(REAL(b.x), REAL(b.y), REAL(b.w), REAL(b.h)), &fmt, &brush);
    }

    void box(Box b, Color color, int radius = 0) {
        SolidBrush brush(color);
        if (!radius) {
            g.FillRectangle(&brush, b.x, b.y, b.w, b.h);
            return;
        }
        GraphicsPath p;
        int d = radius * 2;
        p.AddArc(b.x, b.y, d, d, 180, 90);
        p.AddArc(b.x + b.w - d, b.y, d, d, 270, 90);
        p.AddArc(b.x + b.w - d, b.y + b.h - d, d, d, 0, 90);
        p.AddArc(b.x, b.y + b.h - d, d, d, 90, 90);
        p.CloseFigure();
        g.FillPath(&brush, &p);
    }

    void dot(int x, int y, int r, Color color) {
        SolidBrush brush(color);
        g.FillEllipse(&brush, x - r, y - r, 2 * r, 2 * r);
    }

    void line(int x1, int y1, int x2, int y2, Color c, float thickness = 2) {
        Pen p(c, thickness);
        p.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        g.DrawLine(&p, x1, y1, x2, y2);
    }

    void play(int x, int y, int r, Color color) {
        Point points[] = {{x - r * 2 / 3, y - r}, {x + r, y}, {x - r * 2 / 3, y + r}};
        SolidBrush brush(color);
        g.FillPolygon(&brush, points, 3);
    }

    void folder(int x, int y, Color color) {
        Pen p(color, 1.7f);
        p.SetLineJoin(LineJoinRound);
        Point pts[] = {{x-9,y-7},{x-2,y-7},{x+1,y-4},{x+9,y-4},{x+9,y+7},{x-9,y+7}};
        g.DrawPolygon(&p, pts, 6);
        line(x-9, y-1, x+9, y-1, color, 1.5f);
    }

    void skip(int x, int y, int dir, Color color) {
        Pen p(color, 1.8f);
        g.DrawArc(&p, x - 10, y - 10, 20, 20, dir == 1 ? -54 : -126, dir * 294);
        line(x, y - 14, x + dir * 4, y - 10, color);
        line(x, y - 6, x + dir * 4, y - 10, color);
        label(L"5", {x - 8, y - 9, 16, 18}, 12, color, StringAlignmentCenter, true, true);
    }

    void splash(const Layout &l, bool waiting, const Text &error, bool hot) {
        const int x = l.w / 2, y = l.middle();
        LinearGradientBrush background(Point(0, 0), Point(0, l.h), Color(16, 23, 33), Color(9, 13, 20));
        g.FillRectangle(&background, 0, l.top, l.w, l.h - l.top - l.bottom);
        const auto c = error.empty() ? accent : Color(255, 161, 126);
        const int cy = y - 63;
        dot(x, cy, 48, Color(21, 41, 48));
        Pen ring(Color(45, 88, 91), 1.2f);
        g.DrawEllipse(&ring, x - 48, cy - 48, 96, 96);
        if (error.empty()) {
            play(x - 4, cy, 19, c);
            line(x + 7, cy - 17, x + 20, cy - 6, c, 3);
            line(x + 20, cy + 6, x + 7, cy + 17, c, 3);
        } else {
            line(x, cy - 15, x, cy + 5, c, 4);
            dot(x, cy + 15, 3, c);
        }
        label(waiting ? L"正在读取视频…" : error.empty() ? L"拖放视频到这里" : error,
              {0, y - 4, l.w, 36}, 21, paper, StringAlignmentCenter, true);
#ifdef WITH_FFMPEG
        label(error.empty() ? L"原始数据 .vraw   ·   H.264 / H.265 / AV1 码流" : L"请选择原始数据 .vraw、H.264 / H.265 裸码流或 AV1 IVF / OBU",
#else
        label(error.empty() ? L"原始数据 .vraw   ·   H.265 裸码流" : L"请选择包含完整参数集和图像帧的 H.265 裸码流",
#endif
              {0, y + 30, l.w, 24}, 14, secondary, StringAlignmentCenter);
        if (!waiting) {
            Box b = l.bounds(A::Select);
            box(b, hot ? Color(114, 240, 216) : accent, 10);
            folder(x - 39, b.y + 22, dark);
            label(L"选择文件", {x - 21, b.y, 82, b.h}, 16, dark, StringAlignmentNear, true);
        }
    }

    void details(const Layout &l, const Surface &f, double rate, State state,
                 const DecodeSample &lastSecond, const Text &measurement, const LiveStatus *live) {
        const int x = l.w - l.side;
        const int h = l.h - l.bottom - l.top;
        box({x, l.top, l.side, h}, side);
        box({x, l.top, 1, h}, border);
        int y = l.top + 15;
        const int gap = l.infoGap();
        auto row = [&](const Text &name, const Text &value, Color ink = paper) {
            label(name, {x + 18, y, 95, gap}, 13, secondary);
            label(value, {x + 102, y, l.side - 122, gap}, 14, ink, StringAlignmentFar, false, true);
            y += gap;
        };
        label(L"视频参数", {x + 18, y, 100, 28}, 15, paper, StringAlignmentNear, true);
        Text status = state == S::Ended ? L"已结束" : state == S::Paused ? L"已暂停" :
                      state == S::Stopped ? L"已停止" : state == S::Failed ? L"已中断" :
                      live && live->replay ? L"回放中" :
                      live ? (!live->input.connected ? L"监听中" : live->input.stalled ? L"停顿中" :
                              live->waitingForKey || live->input.waitingAfterDrop ? L"同步中" : L"采集中") : L"播放中";
        dot(l.w - 77, y + 14, 3, accent);
        label(status, {l.w - 70, y, 50, 28}, 13, accent, StringAlignmentFar);
        y += 35;
        row(L"编码", f.codec == hevc::Codec::AV1 ? L"AV1" : f.codec == hevc::Codec::AVC ? L"H.264 / AVC" : L"H.265 / HEVC");
        row(L"分辨率", std::to_wstring(f.width) + L" × " + std::to_wstring(f.height));
        row(L"码流帧率", f.fps > 0 ? fpsText(f.fps) + L" 帧/s" : L"未知");
        if (live) row(L"上秒解码", std::to_wstring(lastSecond.frames) + L" 帧");
        else row(L"播放帧率", fpsText(rate) + L" 帧/s");
        row(L"像素格式", f.format + L"  ·  " + std::to_wstring(f.depth) + L" bit");
        if (live) {
            row(L"接收码流", decimal(live->input.bytes / 1048576.0) + L" MiB");
            row(L"当前帧号", std::to_wstring(f.index));
        } else {
            row(L"文件大小", decimal(f.bytes / 1048576.0) + L" MiB");
            row(L"当前帧", std::to_wstring(f.index + 1) + L" / " + std::to_wstring(f.total));
        }
        y += 12;
        box({x + 21, y, l.side - 42, 1}, border);
        y += 12;
        label(L"本次解码", {x + 18, y, 110, 26}, 15, paper, StringAlignmentNear, true);
        y += 33;
        row(f.backend.mode == hevc::Backend::Hybrid ? L"混合解码" :
            f.backend.combined() ? L"多 GPU 解码" : f.backend.gpu() ? L"GPU 硬件解码" :
            f.backend == hevc::Backend::FFmpegPlain ? L"CPU 无加速" : L"CPU 软件解码",
            (f.backend == hevc::Backend::HiSi ? L"HiSi  " : L"FFmpeg  ") + f.version);
        if (live) {
            const auto &in = live->input;
            row(L"缓存占用", std::to_wstring(in.queued) + L" 帧 · " + decimal(in.queuedBytes / 1048576.0) + L" MiB", accent);
            row(L"连接 / 中断", std::to_wstring(in.connections) + L" / " + std::to_wstring(in.interruptions));
            row(L"缓存丢弃", std::to_wstring(in.dropped) + L" 帧");
            row(L"跳过预览", std::to_wstring(live->previewSkipped) + L" 帧");
            row(L"解码错误", std::to_wstring(live->decodeErrors) + L" 次");
            return;
        }
        row(L"满速实测", measurement, accent);
        if (l.hybrid) {
            row(L"CPU / GPU", f.measuredFps ?
                std::to_wstring(*f.measuredFps - f.measuredGpuFrames) + L" / " +
                std::to_wstring(f.measuredGpuFrames) + L" 帧" : L"—");
        }

        y += 4;
        box({x + 14, y, l.side - 28, gap}, border, 5);
        label(L"播放统计", {x + 18, y, 65, gap}, 13, secondary);
        label(L"解码帧数", {x + 18, y + gap, 65, gap}, 13, secondary);
        label(L"调用耗时", {x + 18, y + 2 * gap, 65, gap}, 13, secondary);
        label(L"估算速度", {x + 18, y + 3 * gap, 65, gap}, 13, secondary);
        auto column = [&](int left, const Text &name, const DecodeSample &sample) {
            auto cell = [&](int i, const Text &text) {
                label(text, {left, y + i * gap, 82, gap}, text.size() > 10 ? 12 : 13,
                      paper, StringAlignmentFar, false, i != 0);
            };
            const auto speed = sample.estimatedFps();
            cell(0, name);
            cell(1, sample.frames ? std::to_wstring(sample.frames) + L" 帧" : L"—");
            cell(2, sample.frames ? decimal(sample.milliseconds(), 3) + L" ms" : L"—");
            cell(3, speed ? decimal(*speed, 1) + L" 帧/s" : L"—");
        };
        column(x + 77, L"本次累计", f.cumulative);
        column(x + 162, L"上一秒", lastSecond);
    }

    void networkBar(const Layout &l, const net::Endpoint &ep, const LiveStatus &live, State state,
                    const Text &error, const video::SaveStatus &saving, A hot) {
        const auto &input = live.input;
        const int y = l.h - l.bottom;
        const Color ink = state == S::Failed || !saving.error.empty() || input.interrupted || input.stalled || !live.lastError.empty()
                          ? Color(255, 161, 126) : accent;
        const Text status = !error.empty() ? error : !saving.error.empty() ? saving.error : reception(live);
        dot(32, y + 28, 4, ink);
        const bool address = !live.replay && l.w >= 1000 && saving.error.empty() && error.empty();
        const int right = live.replay ? l.bounds(A::Replay).x : l.bounds(A::SaveRaw).x;
        label(status, {44, y + 11, right - 60 - (address ? 235 : 0), 34}, 15, ink, StringAlignmentNear, true);
        if (address) label(ep.label(), {right - 245, y + 11, 224, 34}, 14, secondary, StringAlignmentFar, true, true);
        if (live.replay) {
            auto b = l.bounds(A::Replay);
            box(b, hot == A::Replay ? border : active, 8);
            label(L"重新播放", b, 14, accent, StringAlignmentCenter, true);
        } else if (state == S::Playing) {
            auto toggle = [&](A a, bool on, const Text &text) {
                const auto b = l.bounds(a);
                const Color color = on ? Color(255, 168, 139) : paper;
                box(b, hot == a ? border : on ? Color(72, 44, 43) : active, 8);
                if (on) box({b.x + 13, b.y + 13, 9, 9}, color, 2);
                else dot(b.x + 17, b.y + 18, 5, accent);
                label(text, {b.x + 27, b.y, b.w - 32, b.h}, 14, color, StringAlignmentCenter, true);
            };
            toggle(A::SaveRaw, saving.raw, saving.raw ? L"原始数据保存中" : L"保存原始数据");
            toggle(A::SaveStream, saving.stream, saving.stream ?
                   (saving.waitingForKey ? L"等待关键帧" : L"纯码流保存中") : L"保存纯码流");
            const auto b = l.bounds(A::Folder);
            box(b, hot == A::Folder ? border : panel, 8);
            folder(b.x + 16, b.y + 18, secondary);
            label(L"目录", {b.x + 32, b.y, 44, b.h}, 14, paper);
        }
        box({26, y + 53, l.w - 52, 1}, border);
        const int step = (l.w - 100) / 5;
        auto metric = [&](int i, const Text &name, size_t value) {
            const int x = 26 + i * step;
            label(name, {x, y + 62, 55, 36}, 14, secondary);
            label(std::to_wstring(value), {x + 52, y + 62, step - 54, 36}, 16,
                  i > 1 && value ? Color(255, 180, 120) : paper, StringAlignmentNear, true, true);
        };
        metric(0, L"收帧", input.frames);
        metric(1, L"解码", live.decoded);
        metric(2, L"缺帧", input.lost);
        metric(3, L"跳过", live.skipped);
        metric(4, L"坏包", input.invalid);
    }

    void decoderPicker(const Layout &l, const hevc::Backend &selected, const Surface *frame, size_t offset, A hot) {
        const auto b = l.bounds(A::DecoderPanel);
        const int x = b.x;
        box({x - 3, b.y - 2, b.w + 6, b.h + 8}, Color(75, 0, 0, 0), 15);
        box(b, Color(65, 77, 93), 13);
        box({x + 1, b.y + 1, b.w - 2, b.h - 2}, side, 12);
        static const auto processor = cpuName();
        label(L"CPU 软件解码", {x + 15, 60, 109, 32}, 14, paper, StringAlignmentNear, true);
        label(processor, {x + 123, 60, 231, 32}, 12, secondary, StringAlignmentFar);
        auto option = [&](A a, bool chosen, bool enabled) {
            const auto rect = l.bounds(a);
            if (enabled && (chosen || hot == a)) box(rect, chosen ? active : border, 8);
            const int cy = rect.y + rect.h / 2;
            dot(x + 26, cy, 7, chosen ? accent : dim);
            dot(x + 26, cy, 5, side);
            if (chosen) dot(x + 26, cy, 3, accent);
            return !enabled ? dim : chosen ? accent : paper;
        };
        const bool avc = l.codec == hevc::Codec::AVC;
        const bool av1 = l.codec == hevc::Codec::AV1;
        const Text format = av1 ? L"AV1" : avc ? L"AVC" : L"HEVC";
        for (const auto &choice : cpuChoices) {
            const auto area = l.bounds(choice.action);
            const bool enabled = l.codec == hevc::Codec::HEVC || choice.backend != hevc::Backend::HiSi;
            const auto color = option(choice.action, selected == choice.backend, enabled);
            const Text name = choice.action == A::FFmpeg ? L"FFmpeg  " + format : Text(choice.label);
            label(name, {x + 42, area.y, 174, area.h}, 14, color);
            label(enabled ? Text(choice.detail) : L"不支持 " + format, {x + 217, area.y, 132, area.h}, 12,
                  enabled ? secondary : Color(138, 148, 163), StringAlignmentFar);
        }
        box({x + 17, l.gpuTop - 37, b.w - 34, 1}, border);
        label(L"GPU 与混合加速", {x + 15, l.gpuTop - 34, 130, 32}, 14, paper, StringAlignmentNear, true);
        const auto &gpus = hevc::gpuChoices(l.codec);
        const auto rows = l.gpuRows();
        label(gpus.size() > rows ? L"FFmpeg · D3D11VA  /  滚轮查看更多" : L"FFmpeg  ·  D3D11VA",
              {x + 135, l.gpuTop - 34, 219, 32}, 12, secondary, StringAlignmentFar);
        if (gpus.empty())
            label(L"未检测到可用的 D3D11 视频设备", {x + 16, l.gpuTop, 338, 48}, 14, secondary, StringAlignmentCenter);
        for (size_t i = 0; i < rows; ++i) {
            const auto &choice = gpus[offset + i];
            const auto &gpu = *hevc::gpuAdapter(choice.adapters.front());
            const bool depthOk = choice.supports(frame ? frame->depth : 0, l.codec);
            const bool enabled = depthOk && (!frame || (!frame->filmGrain && frame->groups >= choice.lanes()));
            const auto a = gpuAction(i);
            const auto area = l.bounds(a);
            const auto ink = option(a, selected == choice, enabled);
            label(gpuLabel(choice) + (choice.adapters.size() == 1 ? L"   " + gpu.name : Text{}),
                  {x + 42, area.y + 2, 309, 24}, 14, ink, StringAlignmentNear, true);
            const Text capability = !choice.supports(0, l.codec) ? L"不支持 " + format :
                !depthOk ? L"不支持当前位深" : frame && frame->filmGrain ? L"胶片颗粒使用 CPU" :
                !enabled ? L"独立画面组不足" :
                format + (choice.supports(8, l.codec) && choice.supports(10, l.codec) ? L"  8 / 10 位" :
                          choice.supports(8, l.codec) ? L"  8 位" : L"  10 位");
            const Text method = choice.combined() ? L"分组并行" : gpu.vendor;
            label(method + L"   ·   " + capability,
                  {x + 42, area.y + 25, 309, 22}, 12, enabled ? secondary : Color(255, 161, 126));
        }
    }

    void fpsPicker(const Layout &l, const PlaybackFps &setting, double source, A hot) {
        const Box panelBox = l.bounds(A::FpsPanel);
        const int x = panelBox.x, y = panelBox.y;
        box({x - 3, y - 2, panelBox.w + 6, panelBox.h + 8}, Color(60, 0, 0, 0), 15);
        box(panelBox, Color(65, 77, 93), 13);
        box({x + 1, y + 1, panelBox.w - 2, panelBox.h - 2}, side, 12);
        label(L"播放帧率", {x + 14, y + 4, 130, 34}, 15, paper, StringAlignmentNear, true);
        label(L"帧/s", {x + 210, y + 4, 64, 34}, 14, secondary, StringAlignmentFar, false, true);
        for (A a : {A::FixedFps, A::SourceFps}) {
            const bool fixed = a == A::FixedFps;
            const bool selected = fixed != setting.followSource;
            const Box b = l.bounds(a);
            if (hot == a || selected) box(b, hot == a ? border : active, 8);
            const auto ink = selected ? accent : paper;
            dot(b.x + 16, b.y + 20, 7, selected ? accent : dim);
            dot(b.x + 16, b.y + 20, 5, side);
            if (selected) dot(b.x + 16, b.y + 20, 3, accent);
            label(fixed ? L"固定帧率" : L"码流帧率", {b.x + 30, b.y, 100, b.h}, 14, ink);
            if (fixed) {
                label(fpsText(setting.fixed), {x + 171, b.y, 77, b.h}, 15, ink, StringAlignmentCenter, true, true);
            } else {
                label(source > 0 ? fpsText(source) + L" 帧/s" : L"未知，默认 25 帧/s",
                      {b.x + 122, b.y, 142, b.h}, 13, selected ? accent : secondary, StringAlignmentFar);
            }
        }
        for (A a : {A::FpsDown, A::FpsUp}) {
            const auto b = l.bounds(a);
            if (hot == a) box(b, Color(57, 71, 87), 7);
            line(b.x + 11, b.y + 16, b.x + 21, b.y + 16, paper);
            if (a == A::FpsUp) line(b.x + 16, b.y + 11, b.x + 16, b.y + 21, paper);
        }
        for (size_t i = 0; i < setting.presets.size(); ++i) {
            const auto a = presetAction(i);
            const Box b = l.bounds(a);
            const bool selected = !setting.followSource && setting.fixed == setting.presets[i];
            box(b, selected ? accent : hot == a ? Color(58, 70, 87) : border, 7);
            label(fpsText(setting.presets[i]), b, 14, selected ? dark : paper, StringAlignmentCenter, selected, true);
        }
        box({x + 14, y + 199, panelBox.w - 28, 1}, border);
    }
};
} // namespace

BackBuffer::~BackBuffer() {
    if (dc) DeleteDC(dc);
    if (bitmap) DeleteObject(bitmap);
}

HDC BackBuffer::acquire(HDC output, int width, int height) {
    if (!dc) dc = CreateCompatibleDC(output);
    if (width != w || height != h) {
        HBITMAP next = CreateCompatibleBitmap(output, width, height);
        if (!next) return nullptr;
        SelectObject(dc, next);
        if (bitmap) DeleteObject(bitmap);
        bitmap = next;
        w = width;
        h = height;
    }
    return dc;
}

void Player::paint(HDC output) {
    const auto l = layout();
    if (l.w <= 0 || l.h <= 0) return;
    RECT client{};
    GetClientRect(hwnd, &client);
    const int width = client.right, height = client.bottom;
    HDC dc = buffer.acquire(output, width, height);
    if (!dc) return;
    const bool showInfo = frame && info && l.fitsInfo();
    const int vw = l.w - (showInfo ? l.side : 0);
    const int vh = l.h - l.top - l.bottom;
    {
        Canvas c(dc, dpi);
        c.g.Clear(Color(5, 7, 11));
        auto hot = [&](A a) { return hover == a || pressed == a; };
        if (!frame && network) {
            const int y = l.middle();
            c.label(replaying() ? L"原始数据回放" : endpoint.label(), {0, y - 54, l.w, 40}, 24, accent, StringAlignmentCenter, true);
            const Text hint = !failure.empty() ? failure : live.input.connections || !live.input.port ? reception(live) :
                endpoint.udp ? L"等待 UDP 视频数据…" : L"等待 TCP 推流端连接…";
            c.label(hint, {20, y, l.w - 40, 32}, 17, paper, StringAlignmentCenter);
            c.label(replaying() ? path.filename().wstring() :
                    failure.empty() ? L"请在发送端选择相同的传输协议和端口" : L"点击“网口采集”重新设置",
                    {0, y + 40, l.w, 24}, 14, secondary, StringAlignmentCenter);
        } else if (!frame) c.splash(l, waiting, failure, hot(A::Select));
        if (showInfo) {
            const Text measurement = measuring ? L"测速中…" : measureFailed ? L"测速失败" :
                frame->measuredFps ? std::to_wstring(*frame->measuredFps) + L" 帧/s" : L"—";
            c.details(l, *frame, fps(), state, lastSecond, measurement, network ? &live : nullptr);
        }
        if (showInfo && !network) {
            const auto button = l.bounds(A::Measure);
            c.box(button, hot(A::Measure) && !waiting ? Color(39, 83, 82) : active, 7);
            c.label(measuring ? L"测速中…" : L"满速测 1 秒", button, 13, waiting ? secondary : accent,
                    StringAlignmentCenter, true);
        }
        c.box({0, 0, l.w, l.top}, panel);
        c.box({0, l.top - 1, l.w, 1}, border);
        c.box({25, 16, 32, 32}, accent, 9);
        c.play(41, 32, 10, dark);
        c.label(L"视频播放器", {66, 0, 124, l.top}, 17, paper, StringAlignmentNear, true);
        const auto capture = l.bounds(A::Network);
        const bool receiving = network && (state == S::Playing || replaying());
        const auto ink = receiving ? Color(255, 172, 136) : accent;
        c.box(capture, hot(A::Network) ? border : receiving ? Color(64, 44, 43) : active, 8);
        const int nx = capture.x + 21;
        if (receiving) c.box({nx - 6, 26, 12, 12}, ink, 3);
        else {
            c.line(nx, 26, nx - 7, 38, ink, 1.5f);
            c.line(nx, 26, nx + 7, 38, ink, 1.5f);
            c.dot(nx, 26, 3, ink);
            c.dot(nx - 7, 38, 3, ink);
            c.dot(nx + 7, 38, 3, ink);
        }
        c.label(replaying() ? L"退出回放" : receiving ? L"停止采集" : L"网口采集", {capture.x + 37, capture.y, 74, capture.h}, 14, ink);
        int filenameEnd = capture.x - 14;
#ifdef WITH_FFMPEG
        const auto pick = l.bounds(A::Decoder);
        filenameEnd = pick.x - 14;
        if (l.w >= 995) {
            c.label(L"解码方式", {pick.x - 82, 0, 70, l.top}, 14, secondary, StringAlignmentFar);
            filenameEnd -= 80;
        }
        if (network) c.label(decoderLabel(backend), pick, 14, secondary, StringAlignmentCenter, true);
        else {
            c.box(pick, hot(A::Decoder) || decoderMenu ? Color(39, 83, 82) : active, 8);
            c.label(decoderLabel(backend), {pick.x + 4, pick.y, pick.w - 30, pick.h}, 14,
                    accent, StringAlignmentCenter, true);
            const int ax = pick.x + pick.w - 19, ay = decoderMenu ? -2 : 2;
            c.line(ax - 4, 32 - ay, ax, 32 + ay, accent);
            c.line(ax, 32 + ay, ax + 4, 32 - ay, accent);
        }
#endif
        if (!path.empty() && filenameEnd > 258) {
            c.box({200, 22, 1, 20}, border);
            c.label(path.filename().wstring(), {217, 0, filenameEnd - 217, l.top}, 14, secondary);
        }
        Box b = l.bounds(A::Open);
        c.box(b, hot(A::Open) ? Color(58, 69, 85) : border, 8);
        c.folder(b.x + 21, 32, paper);
        c.label(L"打开文件", {b.x + 37, b.y, 74, b.h}, 14, paper);
        b = l.bounds(A::Info);
        c.box(b, hot(A::Info) ? border : showInfo ? active : panel, 8);
        const Color ic = showInfo ? accent : frame ? paper : dim;
        Pen p(ic, 1.6f);
        c.g.DrawEllipse(&p, b.x + 10, 23, 18, 18);
        c.dot(b.x + 19, 28, 1, ic);
        c.line(b.x + 19, 32, b.x + 19, 36, ic);
        c.label(L"媒体信息", {b.x + 34, b.y, 74, b.h}, 14, ic);

        c.box({0, l.h - l.bottom, l.w, l.bottom}, panel);
        const int cy = l.baseline(), cx = l.w / 2;
        if (network) c.networkBar(l, endpoint, live, state, failure, saving, pressed != A::None ? pressed : hover);
        else {
            const Box bar = l.bounds(A::Timeline);
            int barY = bar.y + bar.h / 2;
            const size_t pos = dragging ? position(mouseX) : target;
            double fraction = frame && frame->total > 1 ? double(pos) / (frame->total - 1) : 0;
            if (state == S::Ended && !dragging) fraction = 1;
            int px = bar.x + int(fraction * bar.w);
            c.box({bar.x, barY - 2, bar.w, 4}, Color(52, 63, 79), 2);
            if (frame) {
                if (px > bar.x) c.box({bar.x, barY - 2, px - bar.x, 4}, accent);
                c.dot(px, barY, dragging || hot(A::Timeline) ? 8 : 6, accent);
            }
            const double duration = frame ? frame->total / fps() : 0;
            const auto current = clockText(state == S::Ended && !dragging ? duration : pos / fps());
            const auto titleColor = frame ? paper : dim;
            const auto total = clockText(duration);
            const Box selector = l.bounds(A::Fps);
            const bool longTime = total.size() > 5;
            const bool stacked = selector.x < (longTime ? 206 : 148);
            c.label(current, {24, cy - (stacked ? 23 : 16), 90, stacked ? 22 : 32}, 16,
                    titleColor, StringAlignmentNear, true, true);
            const int timeX = stacked ? 24 : current.size() > 5 ? 106 : 82;
            c.label(stacked ? total : L"/   " + total, {timeX, cy - (stacked ? 1 : 16), 105, stacked ? 22 : 32},
                    15, frame ? secondary : dim, StringAlignmentNear, false, true);
            if (!longTime && selector.x >= 220)
                c.label(L"播放帧率", {selector.x - 77, cy - 16, 68, 32}, 13, secondary, StringAlignmentFar);
            c.box(selector, fpsMenu ? active : hot(A::Fps) ? border : Color(32, 39, 51), 9);
            const int arrow = selector.x + selector.w - 17;
            const int dir = fpsMenu ? 1 : -1;
            c.line(arrow - 4, cy - 2 * dir, arrow, cy + 2 * dir, secondary, 1.6f);
            c.line(arrow, cy + 2 * dir, arrow + 4, cy - 2 * dir, secondary, 1.6f);
            c.label(frameRate.followSource ? L"自动" : L"固定", {selector.x + 9, selector.y, 37, selector.h},
                    13, frameRate.followSource ? accent : secondary, StringAlignmentCenter);
            const auto selectedFps = fpsText(fps());
            c.label(selectedFps + L" 帧/s", {selector.x + 41, selector.y, 78, selector.h},
                    selectedFps.size() > 5 ? 12 : 14, paper, StringAlignmentCenter, true, true);
            if (frame && (dragging || hot(A::Timeline))) {
                const int tip = std::clamp(mouseX - 44, 5, l.w - 93);
                c.box({tip, barY - 43, 88, 29}, border, 7);
                c.label(clockText(position(mouseX) / fps()), {tip, barY - 43, 88, 29},
                        14, paper, StringAlignmentCenter, false, true);
            }
            for (A a : {A::Back, A::Forward, A::Stop})
                if (hot(a)) c.box(l.bounds(a), border, 9);
            c.box({cx - 115, cy - 7, 14, 14}, titleColor, 3);
            c.skip(cx - 60, cy, -1, titleColor);
            c.skip(cx + 60, cy, 1, titleColor);
            c.dot(cx, cy, 25, !frame ? border : hot(A::Play) ? Color(130, 249, 222) : accent);
            if (state == S::Playing && frame) {
                c.box({cx - 7, cy - 9, 5, 18}, dark, 2);
                c.box({cx + 2, cy - 9, 5, 18}, dark, 2);
            } else c.play(cx, cy, 10, frame ? dark : dim);

            c.box({l.w - 216, cy - 18, 134, 36}, Color(32, 39, 51), 9);
            for (A a : {A::Slower, A::Rate, A::Faster}) if (hot(a)) c.box(l.bounds(a), border, 8);
            auto minus = rate == 0 ? dim : titleColor;
            auto plus = rate == int(rates.size()) - 1 ? dim : titleColor;
            c.line(l.w - 204, cy, l.w - 192, cy, minus);
            c.line(l.w - 106, cy, l.w - 94, cy, plus);
            c.line(l.w - 100, cy - 6, l.w - 100, cy + 6, plus);
            const wchar_t *rateText[] = {L"0.25×", L"0.5×", L"0.75×", L"1×", L"1.25×", L"1.5×", L"2×", L"3×", L"4×"};
            c.label(rateText[rate], l.bounds(A::Rate), 15, rate != 3 && frame ? accent : titleColor,
                    StringAlignmentCenter, true, true);
        }
        if (hot(A::Full)) c.box(l.bounds(A::Full), border, 9);
        for (int sx : {-1, 1}) for (int sy : {-1, 1}) {
            int k = full ? 4 : 10, step = full ? 6 : -6;
            int x = l.w - 44 + sx * k, y = cy + sy * k;
            c.line(x, y, x + sx * step, y, secondary);
            c.line(x, y, x, y + sy * step, secondary);
        }
    }
    if (frame && vh > 0 && vw > 0) {
        const double scale = std::min(double(vw) / frame->width, double(vh) / frame->height);
        const int w = int(frame->width * scale * dpi), h = int(frame->height * scale * dpi);
        playback.display().present(dc, *frame, (int(vw * dpi) - w) / 2,
                                   int(l.top * dpi) + (int(vh * dpi) - h) / 2, w, h);
    }
    if (!notice.empty()) {
        Canvas c(dc, dpi);
        const Box toast{(vw - 380) / 2, l.top + 14, 380, 38};
        c.box(toast, panel, 9);
        c.label(notice, toast, 14, paper, StringAlignmentCenter);
    }
    // Paint menus after the DIB, since both can overlap the video.
    if (fpsMenu || decoderMenu) {
        Canvas c(dc, dpi);
        const auto current = pressed != A::None ? pressed : hover;
        if (decoderMenu) c.decoderPicker(l, backend, frame.get(), gpuOffset, current);
        else c.fpsPicker(l, frameRate, sourceFps(), current);
    }
    BitBlt(output, 0, 0, width, height, dc, 0, 0, SRCCOPY);
}
