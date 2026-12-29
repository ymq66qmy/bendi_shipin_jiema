#pragma once

#include "network.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include <windows.h>

// Time in the calling thread can exclude work performed asynchronously.
// Keep the raw operands together so the UI can distinguish this estimate
// from an unthrottled wall-clock measurement.
struct DecodeSample {
    using Duration = std::chrono::steady_clock::duration;
    size_t frames{};
    Duration work{};

    void add(Duration duration) {
        ++frames;
        work += duration;
    }
    double milliseconds() const {
        return std::chrono::duration<double, std::milli>(work).count();
    }
    std::optional<double> estimatedFps() const {
        if (work.count() <= 0) return std::nullopt;
        return frames / std::chrono::duration<double>(work).count();
    }
    bool operator!=(const DecodeSample &other) const {
        return frames != other.frames || work != other.work;
    }
};

struct Surface {
    hevc::Codec codec = hevc::Codec::HEVC;
    int width{}, height{}, depth{};
    size_t index{}, total{}, bytes{};
    double fps{};
    DecodeSample cumulative;
    std::optional<size_t> measuredFps;
    size_t measuredGpuFrames = 0;
    size_t groups = 0;
    hevc::Backend backend = hevc::Backend::HiSi;
    std::wstring version;
    std::wstring format;
    std::unique_ptr<unsigned char[]> pixels;
    size_t capacity{};
};

struct LiveStatus {
    net::Status input;
    size_t decoded = 0, skipped = 0, decodeErrors = 0, previewSkipped = 0;
    std::string lastError;
    bool waitingForKey = true, ended = false;
};

// Wall time determines which sample a frame belongs to, but only active
// decoder time enters the denominator. Exclude presentation and queue waits.
class DecodeRate {
    using Clock = std::chrono::steady_clock;
    Clock::time_point start_;
    DecodeSample current_, previous_;

public:
    explicit DecodeRate(Clock::time_point start = Clock::now()) : start_(start) {}

    DecodeSample lastSecond(Clock::time_point now) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - start_);
        if (elapsed.count() > 0) {
            previous_ = elapsed.count() == 1 ? current_ : DecodeSample{};
            current_ = {};
            start_ += elapsed;
        }
        return previous_;
    }

    void record(Clock::time_point now, Clock::duration work) {
        lastSecond(now);
        current_.add(work);
    }
};

// One producer, one UI consumer. The UI owns its current surface until the
// next successful take(). Waiting for queue space never blocks the UI.
class Playback {
public:
    static constexpr UINT ready = WM_APP + 1;
    explicit Playback(HWND window);
    ~Playback();
    void request(const std::filesystem::path &path, size_t target, bool reopen = false,
                 hevc::Backend backend = hevc::Backend::HiSi, bool measure = false);
    void listen(const net::Endpoint &local, hevc::Backend backend = hevc::Backend::HiSi);
    void stop();
    LiveStatus liveStatus();
    bool take(std::unique_ptr<Surface> &current);
    DecodeSample lastSecond();
    void resetRate();
    std::string error(bool *retryOnCpu = nullptr);

private:
    void resetRequest();
    void run();

    HWND window_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::filesystem::path path_;
    std::optional<net::Endpoint> local_;
    LiveStatus live_;
    size_t target_ = 0;
    hevc::Backend backend_ = hevc::Backend::HiSi;
    std::atomic_ullong generation_{0};
    bool measure_ = false;
    bool reopen_ = false;
    bool quit_ = false;
    std::deque<std::unique_ptr<Surface>> pending_;
    std::vector<std::unique_ptr<Surface>> spare_;
    std::string error_;
    bool retryOnCpu_ = false;
    DecodeRate rate_;
    std::thread worker_;
};
