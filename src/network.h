#pragma once
#include "decoder.h"
#include "protocol.h"
#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace net {
struct Endpoint {
    bool udp = false;
    std::wstring address = L"127.0.0.1";
    uint16_t port = 9000;
    std::wstring label() const {
        return (udp ? L"UDP  " : L"TCP  ") + address + L":" + std::to_wstring(port);
    }
};

struct Status {
    uint16_t port = 0; // zero until bind/listen succeeds
    size_t frames = 0, bytes = 0, lost = 0, invalid = 0;
    size_t connections = 0, interruptions = 0, dropped = 0, queued = 0, queuedBytes = 0;
    bool connected = false, stalled = false, interrupted = false, rebinding = false;
    bool waitingAfterDrop = false;
};

bool validAddress(const std::wstring &ip);
void sendStream(const Endpoint &to, const hevc::Stream &stream, double fps, size_t frames,
                bool legacy = false, unsigned retries = 0);

// One bounded ring of compressed frames. Its clock operates independently of
// the UI and can be exercised with synthetic arrival/departure times.
class FrameBuffer {
    using Clock = std::chrono::steady_clock;
    static constexpr size_t capacity = 60, byteLimit = 32u << 20;
    std::array<Unit, capacity> slots_{};
    size_t head_ = 0, count_ = 0, bytes_ = 0;
    Clock::time_point due_{};
    bool needKey_ = false;
    const Unit &at(size_t n) const { return slots_[(head_ + n) % capacity]; }
public:
    size_t size() const { return count_; }
    size_t bytes() const { return bytes_; }
    bool waitingAfterDrop() const { return needKey_; }
    size_t clear();
    size_t push(Unit unit, Clock::time_point now);
    Clock::time_point readyAt(Clock::time_point now) const;
    Unit pop(Clock::time_point now);
};

// Keep socket reads independent of decoding and rendering. The worker owns
// its sockets. Destroying the receiver also cancels accept and partial reads.
class Receiver {
public:
    using Progress = std::function<void(const Status &)>;
    Receiver(Endpoint local, Progress progress);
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
    bool boundary_ = false;
    bool done_ = false;
    std::exception_ptr error_;
    std::thread worker_;

    void publish(); // caller holds mutex_
    void begin();
    void finish(bool interrupted);
    void enqueue(Unit unit);
    void run(const Endpoint &local);
    void listenOnce(const Endpoint &local);
    void receiveTcp(uintptr_t listener);
    void receiveUdp(uintptr_t socket);
};
} // namespace net
