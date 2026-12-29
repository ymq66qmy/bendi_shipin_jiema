#pragma once
#include "decoder.h"
#include "transport.h"

namespace net {
void sendStream(const Endpoint &to, const hevc::Stream &stream, double fps, size_t frames,
                bool legacy = false, unsigned retries = 0);
} // namespace net
