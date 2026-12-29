#pragma once

#include "network.h"
#include "display.h"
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

struct LiveStatus {
    net::Status input;
    size_t decoded = 0, skipped = 0, decodeErrors = 0, previewSkipped = 0;
    std::string lastError;
    bool waitingForKey = true, ended = false;
    bool replay = false, finished = false;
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
    explicit Playback(HWND window, const ImageOutput &output = bgraOutput());
    const ImageOutput &display() const { return output_; }
    ~Playback();
    void request(const std::filesystem::path &path, size_t target, bool reopen = false,
                 hevc::Backend backend = hevc::Backend::HiSi, bool measure = false);
    void listen(const net::Endpoint &local, hevc::Backend backend = hevc::Backend::HiSi,
                net::ProtocolFactory protocol = net::defaultProtocol,
                std::shared_ptr<net::CaptureObserver> observer = {});
    void replay(const std::filesystem::path &path, hevc::Backend backend = hevc::Backend::HiSi,
                net::ProtocolFactory protocol = net::defaultProtocol);
    void stop();
    LiveStatus liveStatus();
    bool take(std::unique_ptr<Surface> &current);
    DecodeSample lastSecond();
    void resetRate();
    std::string error(bool *retryOnCpu = nullptr);

private:
    void startInput(net::Input input, hevc::Backend backend, net::ProtocolFactory protocol,
                    std::shared_ptr<net::CaptureObserver> observer);
    void resetRequest();
    void run();

    HWND window_;
    const ImageOutput &output_;
    net::ProtocolFactory protocol_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::filesystem::path path_;
    std::optional<net::Input> local_;
    std::shared_ptr<net::CaptureObserver> observer_;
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
