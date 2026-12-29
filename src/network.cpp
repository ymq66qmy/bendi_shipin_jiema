#include "socket_support.h"
#include <thread>

namespace net {
using namespace detail;
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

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

static void receiveTcp(SOCKET listener, const std::atomic_bool &stop, ProtocolParser &parser,
                       FrameEvents &output) {
    while (!stop) {
        if (!readable(listener)) continue;
        const auto handle = accept(listener, nullptr, nullptr);
        if (handle == INVALID_SOCKET) {
            if (WSAGetLastError() == WSAECONNRESET) continue;
            fail("accept failed");
        }
        Socket peer(handle);
        output.begin();
        auto last = Clock::now();
        const bool clean = parser.stream([&](uint8_t *dst, size_t bytes, bool idle) {
            return readExact(handle, listener, dst, bytes, stop, last, idle);
        });
        if (!stop) output.finish(!clean);
    }
}

static void receiveUdp(SOCKET s, const std::atomic_bool &stop, ProtocolParser &parser) {
    // Allow other wire formats to use the full UDP datagram size.
    uint8_t packet[65536];
    while (!stop) {
        parser.tick(Clock::now());
        if (!readable(s)) continue;
        sockaddr_in from{};
        int len = sizeof from;
        const int n = recvfrom(s, reinterpret_cast<char *>(packet), sizeof packet, 0,
                               reinterpret_cast<sockaddr *>(&from), &len);
        if (n == SOCKET_ERROR) {
            if (WSAGetLastError() == WSAECONNRESET) continue;
            fail("recvfrom failed");
        }
        parser.datagram({from.sin_addr.s_addr, from.sin_port}, packet, size_t(n), Clock::now());
    }
}

static void listenOnce(Endpoint &local, const std::atomic_bool &stop, ProtocolParser &parser,
                       FrameEvents &output, bool &bound) {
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
    local.port = ntohs(addr.sin_port);
    bound = true;
    output.listening(local.port);
    if (local.udp) receiveUdp(s, stop, parser);
    else receiveTcp(s, stop, parser, output);
}

void capture(const Endpoint &local, const std::atomic_bool &stop, const ProtocolFactory &factory,
             FrameEvents &output) {
    if (!factory) throw std::invalid_argument("Missing protocol factory");
    Winsock winsock;
    Endpoint bindTo = local;
    bool bound = false;
    while (!stop) {
        auto parser = factory(output);
        if (!parser) throw std::runtime_error("Missing protocol parser");
        try {
            listenOnce(bindTo, stop, *parser, output, bound);
            return;
        } catch (const SocketError &error) {
            if (!bound || (!error.transient() && error.code != WSAEADDRINUSE)) throw;
            output.rebinding();
            for (int i = 0; i < 20 && !stop; ++i) std::this_thread::sleep_for(50ms);
        }
    }
}
} // namespace net
