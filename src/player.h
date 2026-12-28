#pragma once
#include "playback.h"
#include "settings.h"
#include <algorithm>
#include <array>
#include <chrono>

enum class Action { None, Open, Select, HiSi, FFmpeg, Info, Measure, Timeline, Stop, Back, Play, Forward,
                    Slower, Rate, Faster, Full, Fps, FpsPanel, FixedFps, SourceFps, FpsDown, FpsUp,
                    FirstPreset, LastPreset = FirstPreset + PlaybackFps::presets.size() - 1 };
constexpr Action presetAction(size_t i) { return Action(int(Action::FirstPreset) + i); }
enum class State { Empty, Playing, Paused, Stopped, Ended, Failed };

struct Box {
    int x, y, w, h;
    bool contains(int px, int py) const {
        return px >= x && px < x + w && py >= y && py < y + h;
    }
};

struct Layout {
    int w, h;
    static constexpr int top = 64, bottom = 116, side = 264;
    int baseline() const { return h - 48; }
    int middle() const { return top + (h - top - bottom) / 2; }
    bool fitsInfo() const { return h >= 540 && w >= 805; }
    int infoGap() const { return std::clamp((h - top - bottom - 118) / 13, 18, 37); }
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
    void open(const std::filesystem::path &path);
    LRESULT handle(UINT message, WPARAM key, LPARAM data);

private:
    using Clock = std::chrono::steady_clock;
    static constexpr std::array<double, 9> rates{0.25, 0.5, 0.75, 1, 1.25, 1.5, 2, 3, 4};
    HWND hwnd;
    BackBuffer buffer;
    Playback playback;
    std::filesystem::path path;
    std::unique_ptr<Surface> frame;
    std::optional<double> estimatedFps;
    bool measuring = false, measureFailed = false;
    State state = State::Empty;
    PlayerSettings settings;
    hevc::Backend backend = settings.decoder();
    PlaybackFps frameRate = settings.frameRate();
    bool fpsMenu = false;
    double dpi = 1;
    int rate = 3;
    bool info = true, full = false, dragging = false, waiting = false;
    WINDOWPLACEMENT placement{};
    Action hover = Action::None, pressed = Action::None;
    int mouseX = -1;
    size_t target = 0;
    Clock::time_point next;
    std::wstring failure;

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
    void requestFrame(bool reopen = false, bool measure = false);
    void switchDecoder(hevc::Backend selected);
    void tick();
    void invoke(Action action);
    void seek(size_t index);
    void toggleFull();
    void title() const;
};
