#pragma once
#include "transport.h"
#include <cstdio>

namespace net::raw {
void begin(std::FILE *file, bool udp);
void append(std::FILE *file, WireEvent event, Time start, const std::vector<uint8_t> &bytes);
void replay(const std::filesystem::path &path, const std::atomic_bool &stop,
            const ProtocolFactory &factory, FrameEvents &output);
} // namespace net::raw
