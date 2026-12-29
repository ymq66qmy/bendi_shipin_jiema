#pragma once
#include "transport.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <stdexcept>

namespace net::detail {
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

[[noreturn]] inline void fail(const char *name) {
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

inline sockaddr_in address(const Endpoint &ep) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(ep.port);
    if (InetPtonW(AF_INET, ep.address.c_str(), &addr.sin_addr) != 1)
        throw std::runtime_error("Invalid IPv4 address");
    return addr;
}
} // namespace net::detail
