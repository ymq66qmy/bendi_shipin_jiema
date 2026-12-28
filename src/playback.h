#pragma once

#include "decoder.h"
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <windows.h>

struct Surface {
    int width{}, height{}, depth{};
    size_t index{}, total{}, bytes{}, decoded{};
    double fps{}, decodeMs{};
    hevc::Backend backend = hevc::Backend::HiSi;
    std::wstring version;
    std::wstring format;
    std::unique_ptr<unsigned char[]> pixels;
    size_t capacity{};
};

// One producer, one UI consumer. The UI owns its current surface until the
// next successful take(). Waiting for queue space never blocks the UI.
class Playback {
public:
    static constexpr UINT ready = WM_APP + 1;
    explicit Playback(HWND window);
    ~Playback();
    void request(const std::filesystem::path &path, size_t target, bool reopen = false,
                 hevc::Backend backend = hevc::Backend::HiSi);
    bool take(std::unique_ptr<Surface> &current);
    std::string error();

private:
    void run();

    HWND window_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::filesystem::path path_;
    size_t target_ = 0;
    hevc::Backend backend_ = hevc::Backend::HiSi;
    unsigned long long generation_ = 0;
    bool reopen_ = false;
    bool quit_ = false;
    std::deque<std::unique_ptr<Surface>> pending_;
    std::vector<std::unique_ptr<Surface>> spare_;
    std::string error_;
    std::thread worker_;
};
