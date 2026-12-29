#pragma once
#include "frame_buffer.h"
#include "transport.h"
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace net {
struct Status {
    uint16_t port = 0; // zero until bind/listen succeeds
    size_t frames = 0, bytes = 0, lost = 0, invalid = 0;
    size_t connections = 0, interruptions = 0, dropped = 0, queued = 0, queuedBytes = 0;
    bool connected = false, stalled = false, interrupted = false, rebinding = false;
    bool waitingAfterDrop = false;
};

// Keep socket reads independent of decoding and rendering. The worker owns
// its sockets. Destroying the receiver also cancels accept and partial reads.
class Receiver final : private FrameEvents {
public:
    using Progress = std::function<void(const Status &)>;
    Receiver(Input input, Progress progress, ProtocolFactory factory = defaultProtocol,
             CaptureObserver *observer = nullptr);
    ~Receiver();
    // Empty data marks the end of one connection. False means cancellation.
    bool read(Unit &unit, const std::function<bool()> &cancelled);

private:
    std::atomic_bool stop_{false};
    std::mutex mutex_;
    std::condition_variable changed_;
    FrameBuffer queue_;
    Status status_;
    Progress progress_;
    CaptureObserver *observer_;
    bool boundary_ = false;
    bool done_ = false;
    std::exception_ptr error_;
    std::thread worker_;

    void publish(); // caller holds mutex_
    void begin() override;
    void finish(bool interrupted) override;
    void enqueue(Unit unit) override;
    void stalled() override;
    void loss(size_t lost, size_t invalid) override;
    void listening(uint16_t port) override;
    void rebinding() override;
};
} // namespace net
