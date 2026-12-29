#include "network.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <algorithm>
#include <stdexcept>

namespace net {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

[[noreturn]] void fail(const char *name) {
    const int code = WSAGetLastError();
    throw std::runtime_error(std::string(name) + " (Winsock " + std::to_string(code) + ")");
}

struct Winsock {
    Winsock() {
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2, 2), &data)) throw std::runtime_error("WSAStartup failed");
    }
    ~Winsock() { WSACleanup(); }
};

struct Socket {
    SOCKET handle;
    explicit Socket(SOCKET s) : handle(s) {
        if (s == INVALID_SOCKET) fail("Socket creation or accept failed");
    }
    Socket(const Socket &) = delete;
    ~Socket() { closesocket(handle); }
};

sockaddr_in address(const Endpoint &ep) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(ep.port);
    if (InetPtonW(AF_INET, ep.address.c_str(), &addr.sin_addr) != 1)
        throw std::runtime_error("Invalid IPv4 address");
    return addr;
}

bool readable(SOCKET s) {
    fd_set set;
    FD_ZERO(&set);
    FD_SET(s, &set);
    timeval wait{0, 50000};
    int result = select(0, &set, nullptr, nullptr, &wait);
    if (result == SOCKET_ERROR) fail("select failed");
    return result != 0;
}

// TCP may deliver a partial field or concatenate several records.
bool readExact(SOCKET s, uint8_t *dst, size_t bytes, const std::atomic_bool &stop) {
    while (bytes) {
        if (stop) return false;
        if (!readable(s)) continue;
        int n = recv(s, reinterpret_cast<char *>(dst), int(bytes), 0);
        if (n == SOCKET_ERROR) fail("recv failed");
        if (!n) throw std::runtime_error("TCP disconnected before HVS1 end record");
        dst += n;
        bytes -= n;
    }
    return true;
}
} // namespace

bool validAddress(const std::wstring &ip) {
    in_addr addr{};
    return InetPtonW(AF_INET, ip.c_str(), &addr) == 1;
}

void sendStream(const Endpoint &to, const hevc::Stream &stream, double fps, size_t frames) {
    if (!stream.repeatable()) throw std::runtime_error("Input must start with an IDR and parameter sets");
    if (!frames || frames > stream.size() || frames > UINT32_MAX || !(fps >= 0 && fps <= 1000))
        throw std::runtime_error("Invalid frame count or fps");
    Winsock winsock;
    Socket peer(socket(AF_INET, to.udp ? SOCK_DGRAM : SOCK_STREAM, 0));
    const auto addr = address(to);
    if (connect(peer.handle, reinterpret_cast<const sockaddr *>(&addr), sizeof addr)) fail("connect failed");
    auto write = [&](const std::vector<uint8_t> &packet) {
        size_t pos = 0;
        while (pos < packet.size()) {
            const int n = send(peer.handle, reinterpret_cast<const char *>(packet.data() + pos),
                               int(packet.size() - pos), 0);
            if (n <= 0 || (to.udp && size_t(n) != packet.size())) fail("send failed");
            pos += n;
        }
    };
    const auto &keys = stream.groups(hevc::Backend::FFmpeg);
    const auto start = Clock::now();
    for (size_t i = 0; i < frames; ++i) {
        if (fps) std::this_thread::sleep_until(start + std::chrono::duration<double>(i / fps));
        if (stream.length(i) > maxFrame) throw std::runtime_error("Access unit exceeds 8 MiB");
        const auto key = std::binary_search(keys.begin(), keys.end(), i);
        Header h{uint32_t(i), uint32_t(stream.length(i)), 0, key ? Independent : 0u};
        do {
            write(record(h, stream.data(i), to.udp));
            h.offset += to.udp ? uint32_t(fragmentSize) : h.bytes;
        } while (h.offset < h.bytes);
    }
    const auto end = record({uint32_t(frames), 0, 0, End}, nullptr, to.udp);
    write(end);
    if (to.udp) {
        write(end);
        write(end);
    } else shutdown(peer.handle, SD_SEND);
}

Receiver::Receiver(Endpoint local, Progress progress)
    : worker_([this, local = std::move(local), progress = std::move(progress)] {
        std::exception_ptr error;
        try { run(local, progress); }
        catch (...) { error = std::current_exception(); }
        std::lock_guard lock(mutex_);
        error_ = error;
        done_ = true;
        changed_.notify_one();
    }) {}

Receiver::~Receiver() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    changed_.notify_one();
    worker_.join();
}

bool Receiver::read(Unit &unit, const std::function<bool()> &cancelled) {
    std::unique_lock lock(mutex_);
    while (!cancelled() && queue_.empty() && !done_) changed_.wait_for(lock, 50ms);
    if (cancelled()) return false;
    if (queue_.empty()) {
        if (error_) std::rethrow_exception(error_);
        return false;
    }
    unit = std::move(queue_.front());
    queuedBytes_ -= unit.data.size();
    queue_.pop_front();
    changed_.notify_one();
    return true;
}

void Receiver::run(const Endpoint &local, const Progress &progress) {
    Winsock winsock;
    Socket server(socket(AF_INET, local.udp ? SOCK_DGRAM : SOCK_STREAM, 0));
    const SOCKET s = server.handle;
    auto addr = address(local);
    const int exclusive = 1;
    if (setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char *>(&exclusive), sizeof exclusive))
        fail("SO_EXCLUSIVEADDRUSE failed");
    if (local.udp) {
        const int buffer = 8 << 20;
        if (setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char *>(&buffer), sizeof buffer))
            fail("SO_RCVBUF failed");
    }
    if (bind(s, reinterpret_cast<const sockaddr *>(&addr), sizeof addr)) fail("bind failed");
    if (!local.udp && listen(s, 1)) fail("listen failed");
    int len = sizeof addr;
    if (getsockname(s, reinterpret_cast<sockaddr *>(&addr), &len)) fail("getsockname failed");
    Status status;
    status.port = ntohs(addr.sin_port);
    progress(status);

    auto enqueue = [&](Unit unit) {
        std::unique_lock lock(mutex_);
        auto full = [&] { return queue_.size() >= 60 || queuedBytes_ + unit.data.size() > (32u << 20); };
        // TCP provides backpressure. UDP cannot, so skip stale input on overload.
        if (local.udp) {
            while (full()) {
                queuedBytes_ -= queue_.front().data.size();
                queue_.pop_front();
                ++status.lost;
            }
        } else changed_.wait(lock, [&] { return stop_ || !full(); });
        if (stop_) return;
        queuedBytes_ += unit.data.size();
        status.bytes += unit.data.size();
        ++status.frames;
        queue_.push_back(std::move(unit));
        lock.unlock();
        changed_.notify_one();
    };

    if (!local.udp) {
        while (!stop_ && !readable(s)) {}
        if (stop_) return;
        Socket peer(accept(s, nullptr, nullptr));
        status.connected = true;
        progress(status);
        uint8_t header[headerSize], tail[tailSize];
        while (readExact(peer.handle, header, sizeof header, stop_)) {
            const auto h = parseHeader(header, false);
            if (!h || h->number != status.frames) throw std::runtime_error("Invalid TCP header or frame number");
            Unit unit{h->number, h->flags == Independent, std::vector<uint8_t>(h->bytes)};
            if (!readExact(peer.handle, unit.data.data(), h->bytes, stop_) ||
                !readExact(peer.handle, tail, sizeof tail, stop_)) return;
            if (!validTail(tail)) throw std::runtime_error("Invalid TCP frame tail");
            if (h->flags == End) return;
            enqueue(std::move(unit));
            progress(status);
        }
        return;
    }

    sockaddr_in peer{};
    uint8_t packet[headerSize + fragmentSize + tailSize];
    Reassembler assembler(enqueue);
    auto last = Clock::now(), deadline = Clock::time_point::max();
    while (!stop_ && !assembler.complete()) {
        const auto now = Clock::now();
        if (now >= deadline) break;
        if (status.connected && now - last > 5s) throw std::runtime_error("UDP timed out before HVS1 end record");
        if (!readable(s)) continue;
        sockaddr_in from{};
        len = sizeof from;
        const int n = recvfrom(s, reinterpret_cast<char *>(packet), sizeof packet, 0,
                               reinterpret_cast<sockaddr *>(&from), &len);
        if (n == SOCKET_ERROR && WSAGetLastError() != WSAEMSGSIZE) fail("recvfrom failed");
        if (status.connected && (from.sin_addr.s_addr != peer.sin_addr.s_addr || from.sin_port != peer.sin_port))
            continue;
        const auto before = status.frames, missing = assembler.lost;
        if (n < 0 || !assembler.accept(packet, size_t(n))) {
            ++status.invalid;
            progress(status);
            continue;
        }
        last = Clock::now();
        if (assembler.ending() && deadline == Clock::time_point::max()) deadline = last + 150ms;
        status.lost += assembler.lost - missing;
        if (!status.connected || status.frames != before || assembler.lost != missing) {
            peer = from;
            status.connected = true;
            progress(status);
        }
    }
    const auto missing = assembler.lost;
    assembler.finish();
    status.lost += assembler.lost - missing;
    progress(status);
}
} // namespace net
