#pragma once
#include "parser.h"
#include <atomic>
#include <string>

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

// The capture worker owns the sockets. A parser is recreated after a rebind.
void capture(const Endpoint &local, const std::atomic_bool &stop, const ProtocolFactory &factory,
             FrameEvents &output);
} // namespace net
