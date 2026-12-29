#include "network.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <algorithm>
#include <deque>
#include <random>
#include <stdexcept>

namespace net {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

auto stallThreshold(uint32_t periodUs) {
    return std::max(500ms, std::chrono::milliseconds(std::min(periodUs, 100000000u) / 500));
}

struct SocketError : std::runtime_error {
    int code;
    SocketError(const char *name, int value)
        : std::runtime_error(std::string(name) + " (Winsock " + std::to_string(value) + ")"), code(value) {}
    bool transient() const {
        return code == WSAENETDOWN || code == WSAENETRESET || code == WSAENETUNREACH ||
               code == WSAEHOSTUNREACH || code == WSAETIMEDOUT || code == WSAEADDRNOTAVAIL ||
               code == WSAECONNABORTED || code == WSAENOBUFS;
    }
};

[[noreturn]] void fail(const char *name) {
    throw SocketError(name, WSAGetLastError());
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

// A newly connected sender can replace a half-open connection even while
// the previous sender has only delivered part of a header/payload.
enum class Read { Data, Idle, Closed };
Read readExact(SOCKET s, SOCKET listener, uint8_t *dst, size_t bytes, const std::atomic_bool &stop,
               Clock::time_point &last, bool allowIdle = false) {
    size_t pos = 0;
    while (pos < bytes && !stop) {
        fd_set set;
        FD_ZERO(&set);
        FD_SET(s, &set);
        FD_SET(listener, &set);
        timeval timeout{0, 50000};
        const int rc = select(0, &set, nullptr, nullptr, &timeout);
        if (rc == SOCKET_ERROR || FD_ISSET(listener, &set)) return Read::Closed;
        if (!rc) {
            if (allowIdle && !pos) return Read::Idle;
            if (Clock::now() - last > 5s) return Read::Closed;
            continue;
        }
        const int n = recv(s, reinterpret_cast<char *>(dst + pos), int(bytes - pos), 0);
        if (n <= 0) return Read::Closed;
        last = Clock::now();
        pos += n;
    }
    return stop ? Read::Closed : Read::Data;
}
} // namespace

bool validAddress(const std::wstring &ip) {
    in_addr addr{};
    return InetPtonW(AF_INET, ip.c_str(), &addr) == 1;
}

void sendStream(const Endpoint &to, const hevc::Stream &stream, double fps, size_t frames,
                bool legacy, unsigned retries) {
    if (!stream.repeatable()) throw std::runtime_error("Input must start with an IDR and parameter sets");
    if (!frames || frames > stream.size() || frames > UINT32_MAX || !(fps == 0 || (fps >= 0.01 && fps <= 1000)))
        throw std::runtime_error("Invalid frame count or fps");
    Winsock winsock;
    const auto addr = address(to);
    const auto &keys = stream.groups(hevc::Backend::FFmpeg);
    const auto period = !legacy && fps ? uint32_t(1000000 / fps + 0.5) : 0u;
    size_t i = 0;
    unsigned attempts = 0;
    for (;;) {
        Socket peer(socket(AF_INET, to.udp ? SOCK_DGRAM : SOCK_STREAM, 0));
        const DWORD timeout = 5000;
        if (setsockopt(peer.handle, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&timeout), sizeof timeout))
            fail("SO_SNDTIMEO failed");
        auto write = [&](const std::vector<uint8_t> &packet) {
            size_t pos = 0;
            while (pos < packet.size()) {
                const int n = send(peer.handle, reinterpret_cast<const char *>(packet.data() + pos),
                                   int(packet.size() - pos), 0);
                if (n <= 0 || (to.udp && size_t(n) != packet.size())) return false;
                pos += n;
            }
            return true;
        };
        if (!connect(peer.handle, reinterpret_cast<const sockaddr *>(&addr), sizeof addr)) {
            const uint32_t id = legacy ? 0u : std::max(1u, uint32_t(std::random_device{}()));
            auto next = Clock::now();
            for (; i < frames; ++i) {
                if (fps) {
                    std::this_thread::sleep_until(next);
                    next = std::max(next, Clock::now() - 50ms) +
                        std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1 / fps));
                }
                if (stream.length(i) > maxFrame) throw std::runtime_error("Access unit exceeds 8 MiB");
                const auto key = std::binary_search(keys.begin(), keys.end(), i);
                Header h{uint32_t(i), uint32_t(stream.length(i)), 0, key ? Independent : 0u, id, period};
                if (id) h.crc = checksum(stream.data(i), h.bytes);
                while (h.offset < h.bytes && write(record(h, stream.data(i), to.udp)))
                    h.offset += to.udp ? uint32_t(fragmentSize) : h.bytes;
                if (h.offset < h.bytes) break;
            }
            if (i == frames) {
                const auto end = record({uint32_t(frames), 0, 0, End, id}, nullptr, to.udp);
                if (write(end)) {
                    if (to.udp) { write(end); write(end); }
                    else shutdown(peer.handle, SD_SEND);
                    return;
                }
            }
        }
        if (to.udp || attempts >= retries) fail("connect/send failed");
        i = stream.restart(std::min(i, frames - 1), hevc::Backend::FFmpeg);
        std::this_thread::sleep_for(std::chrono::milliseconds(250u << std::min(attempts, 3u)));
        ++attempts;
    }
}

Receiver::Receiver(Endpoint local, Progress progress)
    : progress_(std::move(progress)), worker_([this, local = std::move(local)] {
        std::exception_ptr error;
        try { run(local); }
        catch (...) { error = std::current_exception(); }
        std::lock_guard lock(mutex_);
        error_ = error;
        done_ = true;
        changed_.notify_one();
    }) {}

Receiver::~Receiver() {
    stop_ = true;
    changed_.notify_one();
    worker_.join();
}

void Receiver::publish() {
    status_.queued = queue_.size();
    status_.queuedBytes = queue_.bytes();
    status_.waitingAfterDrop = queue_.waitingAfterDrop();
    progress_(status_);
}

void Receiver::begin() {
    std::lock_guard lock(mutex_);
    // A new session supersedes any backlog and pending end marker.
    status_.dropped += queue_.clear();
    ++status_.connections;
    status_.connected = true;
    status_.interrupted = status_.stalled = boundary_ = false;
    publish();
    changed_.notify_one();
}

void Receiver::finish(bool interrupted) {
    std::lock_guard lock(mutex_);
    if (interrupted) ++status_.interruptions;
    status_.interrupted = interrupted;
    status_.connected = status_.stalled = false;
    boundary_ = true;
    publish();
    changed_.notify_one();
}

void Receiver::enqueue(Unit unit) {
    std::lock_guard lock(mutex_);
    if (stop_) return;
    unit.connection = status_.connections;
    status_.bytes += unit.data.size();
    ++status_.frames;
    status_.stalled = false;
    status_.dropped += queue_.push(std::move(unit), Clock::now());
    publish();
    changed_.notify_one();
}

bool Receiver::read(Unit &unit, const std::function<bool()> &cancelled) {
    std::unique_lock lock(mutex_);
    while (!cancelled() && !done_) {
        const auto now = Clock::now();
        if (queue_.size() && queue_.readyAt(now) <= now) {
            unit = queue_.pop(now);
            publish();
            return true;
        }
        if (boundary_ && !queue_.size()) {
            boundary_ = false;
            unit = {};
            unit.connection = status_.connections;
            return true;
        }
        changed_.wait_until(lock, std::min(now + 50ms, queue_.readyAt(now)));
    }
    if (!cancelled() && error_) std::rethrow_exception(error_);
    return false;
}

void Receiver::run(const Endpoint &local) {
    Winsock winsock;
    Endpoint bindTo = local;
    while (!stop_) {
        try {
            listenOnce(bindTo);
            return;
        } catch (const SocketError &error) {
            // Fail fast on a bad initial address or an occupied port. After
            // successful startup, an adapter may temporarily disappear.
            if (!status_.port || (!error.transient() && error.code != WSAEADDRINUSE)) throw;
            bindTo.port = status_.port;
            if (status_.connected) finish(true);
            {
                std::lock_guard lock(mutex_);
                status_.rebinding = true;
                publish();
            }
            for (int i = 0; i < 20 && !stop_; ++i) std::this_thread::sleep_for(50ms);
        }
    }
}

void Receiver::listenOnce(const Endpoint &local) {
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
    if (!local.udp && listen(s, SOMAXCONN)) fail("listen failed");
    int len = sizeof addr;
    if (getsockname(s, reinterpret_cast<sockaddr *>(&addr), &len)) fail("getsockname failed");
    {
        std::lock_guard lock(mutex_);
        status_.port = ntohs(addr.sin_port);
        status_.rebinding = false;
        publish();
    }
    if (local.udp) receiveUdp(s);
    else receiveTcp(s);
}

void Receiver::receiveTcp(uintptr_t listener) {
    while (!stop_) {
        if (!readable(listener)) continue;
        const auto handle = accept(listener, nullptr, nullptr);
        if (handle == INVALID_SOCKET) {
            if (WSAGetLastError() == WSAECONNRESET) continue;
            fail("accept failed");
        }
        Socket peer(handle);
        begin();
        bool clean = false;
        std::optional<uint32_t> session, expected;
        auto last = Clock::now();
        auto threshold = stallThreshold(0);
        auto read = [&](uint8_t *dst, size_t bytes, bool idle = false) {
            return readExact(handle, listener, dst, bytes, stop_, last, idle);
        };
        uint8_t header[extendedSize], tail[tailSize];
        while (!stop_) {
            const auto rc = read(header, headerSize, true);
            if (rc == Read::Closed) break;
            if (rc == Read::Idle) {
                if (Clock::now() - last > threshold) {
                    std::lock_guard lock(mutex_);
                    if (!status_.stalled) { status_.stalled = true; publish(); }
                }
                continue;
            }
            const bool extended = header[3] == '2';
            if (extended && read(header + headerSize, extendedSize - headerSize) != Read::Data) break;
            const auto h = parseHeader(header, extended ? extendedSize : headerSize, false);
            if (!h || (session && h->session != *session)) {
                std::lock_guard lock(mutex_);
                ++status_.invalid;
                break; // no trustworthy length: discard this connection only
            }
            session = h->session;
            threshold = stallThreshold(h->periodUs);
            Unit unit{h->number, h->flags == Independent, std::vector<uint8_t>(h->bytes), h->periodUs};
            if (read(unit.data.data(), h->bytes) != Read::Data || read(tail, sizeof tail) != Read::Data) break;
            const bool valid = validTail(tail) && (!h->session || checksum(unit.data.data(), h->bytes) == h->crc);
            {
                std::lock_guard lock(mutex_);
                if (expected && h->number > *expected) status_.lost += h->number - *expected;
                if (!valid) {
                    ++status_.invalid;
                    if (h->flags != End) ++status_.lost;
                    publish();
                }
            }
            if (h->flags == End) { clean = valid; break; }
            expected = h->number + 1;
            if (valid) enqueue(std::move(unit));
        }
        if (!stop_) finish(!clean);
    }
}

void Receiver::receiveUdp(uintptr_t s) {
    struct Source {
        uint32_t ip, session;
        uint16_t port;
        bool operator==(const Source &b) const {
            return ip == b.ip && port == b.port && session == b.session;
        }
    };
    std::optional<Source> peer, timedOut;
    std::deque<Source> retired;
    std::optional<Reassembler> assembler;
    auto last = Clock::now(), deadline = Clock::time_point::max();
    auto threshold = stallThreshold(0);
    size_t lost = 0, corrupt = 0;
    auto publishLoss = [&] {
        if (lost == assembler->lost && corrupt == assembler->corrupt) return;
        std::lock_guard lock(mutex_);
        status_.lost += assembler->lost - lost;
        status_.invalid += assembler->corrupt - corrupt;
        lost = assembler->lost;
        corrupt = assembler->corrupt;
        publish();
    };
    auto retireSource = [&](Source source) {
        if (!source.session) return;
        retired.push_back(source);
        if (retired.size() > 16) retired.pop_front();
    };
    auto closeSource = [&](bool interrupted, bool retire) {
        assembler->finish();
        publishLoss();
        if (retire) retireSource(*peer);
        else timedOut = peer;
        peer.reset();
        assembler.reset();
        finish(interrupted);
    };
    uint8_t packet[extendedSize + fragmentSize + tailSize];
    while (!stop_) {
        const auto now = Clock::now();
        if (peer) {
            assembler->expire(now);
            publishLoss();
            if (assembler->complete() || now >= deadline) closeSource(false, true);
            else if (now - last >= std::max(5000ms, threshold * 2)) closeSource(true, false);
            else if (now - last >= threshold) {
                std::lock_guard lock(mutex_);
                if (!status_.stalled) { status_.stalled = true; publish(); }
            }
        }
        if (!readable(s)) continue;
        sockaddr_in from{};
        int len = sizeof from;
        const int n = recvfrom(s, reinterpret_cast<char *>(packet), sizeof packet, 0,
                               reinterpret_cast<sockaddr *>(&from), &len);
        if (n == SOCKET_ERROR && WSAGetLastError() != WSAEMSGSIZE) {
            if (WSAGetLastError() == WSAECONNRESET) continue;
            fail("recvfrom failed");
        }
        const auto h = n < 0 ? std::nullopt : parseHeader(packet, size_t(n), true);
        if (!h) {
            std::lock_guard lock(mutex_);
            ++status_.invalid;
            publish();
            continue;
        }
        const Source source{from.sin_addr.s_addr, h->session, from.sin_port};
        if (std::find(retired.begin(), retired.end(), source) != retired.end()) continue;
        const bool restart = !h->session && peer && *peer == source && !h->number &&
            h->flags == Independent && assembler->next() && (now - last > 500ms || assembler->next() >= 8);
        if (peer && (restart || !(*peer == source))) {
            // Ignore other senders while active. Allow a quick restart from
            // the same host with a fresh session or source port.
            if (h->flags == End || (now - last < 500ms &&
                (peer->ip != source.ip || (!h->session && h->flags != Independent)))) continue;
            closeSource(true, true);
        }
        if (!peer) {
            if (h->flags == End) continue;
            // An idle sender may resume with the same session. Once a
            // different stream starts, its delayed packets must stay retired.
            if (timedOut && !(*timedOut == source)) retireSource(*timedOut);
            timedOut.reset();
            peer = source;
            begin();
            assembler.emplace([&](Unit unit) { enqueue(std::move(unit)); });
            last = Clock::now();
            deadline = Clock::time_point::max();
            lost = corrupt = 0;
        }
        if (!assembler->accept(packet, size_t(n), Clock::now())) {
            std::lock_guard lock(mutex_);
            ++status_.invalid;
            publish();
            continue;
        }
        if (assembler->fresh) {
            last = Clock::now();
            threshold = stallThreshold(h->periodUs);
        }
        if (assembler->ending() && deadline == Clock::time_point::max()) deadline = last + 150ms;
        publishLoss();
    }
}
} // namespace net
