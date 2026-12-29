#pragma once
#include "parser.h"
#include <atomic>
#include <filesystem>
#include <string>
#include <variant>

namespace net {
struct Endpoint {
    bool udp = false;
    std::wstring address = L"127.0.0.1";
    uint16_t port = 9000;
    std::wstring label() const {
        return (udp ? L"UDP  " : L"TCP  ") + address + L":" + std::to_wstring(port);
    }
};

bool validAddress(const std::wstring &ip);

// A file source feeds the same parser as its live endpoint.
using Input = std::variant<Endpoint, std::filesystem::path>;

enum class Part : uint8_t { TcpStart = 1, TcpData, TcpEnd, Datagram, Reset };
struct WireEvent {
    Part part;
    Peer peer;
    Time time;
};

// All buffers are borrowed. Implementations must not wait for disk I/O here.
class CaptureObserver {
public:
    virtual ~CaptureObserver() = default;
    virtual void received(WireEvent event, const uint8_t *data, size_t size) = 0;
    virtual void parsed(const Unit &unit) = 0;
};

// The capture worker owns the sockets. A parser is recreated after a rebind.
void capture(const Endpoint &local, const std::atomic_bool &stop, const ProtocolFactory &factory,
             FrameEvents &output, CaptureObserver *observer = nullptr);
} // namespace net
