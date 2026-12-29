#pragma once
#include "playback.h"
#include "recording.h"
#include "settings.h"
#include <algorithm>
#include <array>
#include <chrono>

enum class Action { None, Open, Network, SaveRaw, SaveStream, Folder, Replay, Select, Decoder, DecoderPanel, HiSi, FFmpeg, FFmpegPlain, Info, Measure, Timeline, Stop, Back, Play, Forward,
                    Slower, Rate, Faster, Full, Fps, FpsPanel, FixedFps, SourceFps, FpsDown, FpsUp,
                    FirstPreset, LastPreset = FirstPreset + PlaybackFps::presets.size() - 1, FirstGpu };
constexpr Action presetAction(size_t i) { return Action(int(Action::FirstPreset) + i); }
constexpr Action gpuAction(size_t i) { return Action(int(Action::FirstGpu) + i); }
constexpr size_t gpuRow(Action a) { return size_t(int(a) - int(Action::FirstGpu)); }
enum class State { Empty, Playing, Paused, Stopped, Ended, Failed };

struct CpuChoice {
    Action action;
    hevc::Backend::Mode backend;
    const wchar_t *label, *detail;
};
inline constexpr CpuChoice cpuChoices[] = {
    {Action::HiSi, hevc::Backend::HiSi, L"海思  H.265", L"海思 SDK"},
    {Action::FFmpeg, hevc::Backend::FFmpeg, L"FFmpeg  HEVC", L"CPU 自动优化"},
    {Action::FFmpegPlain, hevc::Backend::FFmpegPlain, L"FFmpeg  无加速", L"单线程 · 关闭 SIMD"},
};

struct Box {
    int x, y, w, h;
    bool contains(int px, int py) const {
        return px >= x && px < x + w && py >= y && py < y + h;
    }
};

struct Layout {
    int w, h;
    bool hybrid = false;
    hevc::Codec codec = hevc::Codec::HEVC;
    static constexpr int top = 64, bottom = 116, side = 264;
    static constexpr int cpuTop = 96, gpuTop = cpuTop + 40 * int(std::size(cpuChoices)) + 42;
    int baseline() const { return h - 48; }
    int middle() const { return top + (h - top - bottom) / 2; }
    bool fitsInfo() const { return h >= 540 && w >= 805; }
    size_t gpuRows() const {
        return std::min(hevc::gpuChoices(codec).size(), size_t(std::max(1, (h - gpuTop - 20) / 54)));
    }
    int infoGap() const { return std::clamp((h - top - bottom - 118) / (hybrid ? 14 : 13), 18, 37); }
    Box bounds(Action a) const;
};

class BackBuffer {
public:
    ~BackBuffer();
    HDC acquire(HDC output, int width, int height);

private:
    HDC dc{};
    HBITMAP bitmap{};
    int w{}, h{};
};

class Player {
public:
    explicit Player(HWND window);
    void open(const std::filesystem::path &path, bool raw = false);
    LRESULT handle(UINT message, WPARAM key, LPARAM data);

private:
    using Clock = std::chrono::steady_clock;
    static constexpr std::array<double, 9> rates{0.25, 0.5, 0.75, 1, 1.25, 1.5, 2, 3, 4};
    HWND hwnd;
    BackBuffer buffer;
    Playback playback;
    std::filesystem::path path;
    net::Endpoint endpoint;
    LiveStatus live;
    std::filesystem::path directory;
    std::shared_ptr<video::Recorder> recorder;
    video::SaveStatus saving;
    bool network = false;
    bool replaying() const { return network && !path.empty(); }
    std::unique_ptr<Surface> frame;
    DecodeSample lastSecond;
    bool measuring = false, measureFailed = false;
    State state = State::Empty;
    PlayerSettings settings;
    hevc::Backend preferred = settings.decoder();
    hevc::Backend backend = preferred;
    PlaybackFps frameRate = settings.frameRate();
    bool fpsMenu = false;
    bool decoderMenu = false;
    size_t gpuOffset = 0;
    std::wstring notice;
    double dpi = 1;
    int rate = 3;
    bool info = true, full = false, dragging = false, waiting = false;
    WINDOWPLACEMENT placement{};
    Action hover = Action::None, pressed = Action::None;
    int mouseX = -1;
    size_t target = 0;
    Clock::time_point next;
    std::wstring failure;

    hevc::Codec codec() const { return frame ? frame->codec : hevc::Codec::HEVC; }
    double sourceFps() const { return frame ? frame->fps : 0; }
    double fps() const { return frameRate.effective(sourceFps()); }
    Clock::duration interval() const;
    void selectFps(Action action);
    Layout layout() const;
    Action hit(int x, int y) const;
    size_t position(int x) const;
    void paint(HDC output);
    void schedule() const;
    void update() const { InvalidateRect(hwnd, nullptr, FALSE); }
    void choose();
    void chooseNetwork();
    void startNetwork(const std::filesystem::path &recording = {});
    void stopNetwork();
    void tickNetwork();
    void requestFrame(bool reopen = false, bool measure = false);
    void switchDecoder(hevc::Backend selected);
    void cycleDecoder();
    bool available(const hevc::Backend &choice) const;
    void showNotice(const wchar_t *text);
    void tick();
    void invoke(Action action);
    void seek(size_t index);
    void toggleFull();
    void title() const;
};
