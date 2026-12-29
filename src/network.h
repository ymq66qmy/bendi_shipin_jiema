#pragma once
#include "decoder.h"
#include "protocol.h"
#include <atomic>
#include <condition_variable>
#include <deque>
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
    bool connected = false;
};

bool validAddress(const std::wstring &ip);
void sendStream(const Endpoint &to, const hevc::Stream &stream, double fps, size_t frames);

// Keep socket reads independent of decoding and rendering. The worker owns
// its sockets. Destroying the receiver also cancels accept and partial reads.
class Receiver {
public:
    using Progress = std::function<void(const Status &)>;
    Receiver(Endpoint local, Progress progress);
    ~Receiver();
    bool read(Unit &unit, const std::function<bool()> &cancelled);

private:
    std::atomic_bool stop_{false};
    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<Unit> queue_;
    size_t queuedBytes_ = 0;
    bool done_ = false;
    std::exception_ptr error_;
    std::thread worker_;

    void run(const Endpoint &local, const Progress &progress);
};
} // namespace net
