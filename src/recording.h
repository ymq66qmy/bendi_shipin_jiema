#pragma once
#include "transport.h"
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace video {
struct SaveStatus {
    bool raw = false, stream = false, waitingForKey = false;
    std::wstring error;
};

// One per listener. The capture worker only snapshots borrowed buffers;
// opening, validation, writing and closing all run on a separate worker.
class Recorder final : public net::CaptureObserver {
public:
    Recorder(std::filesystem::path directory, bool udp);
    ~Recorder();
    void set(bool raw, bool stream);
    SaveStatus status() const;
    void received(net::WireEvent event, const uint8_t *data, size_t size) override;
    void parsed(const net::Unit &unit) override;

private:
    enum Mode : unsigned { Raw = 1, Stream = 2 };
    struct Job {
        unsigned mode = 0; // zero is an ordered change of enabled outputs
        unsigned enabled = 0;
        net::WireEvent event{};
        net::Unit unit;
    };
    const std::filesystem::path directory_;
    const bool udp_;
    std::atomic_uint enabled_{0};
    mutable std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<Job> queue_;
    size_t bytes_ = 0;
    bool quitting_ = false;
    SaveStatus status_;
    std::thread worker_;
    void submit(Job job, const uint8_t *data, size_t length);
    void run();
};
} // namespace video
