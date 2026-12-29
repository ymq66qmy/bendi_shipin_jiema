#pragma once
#include <chrono>
#include <cstdint>
#include <vector>

namespace video {
// One displayable access unit in decode order. No wire headers. A discontinuity
// is signalled by a sequence gap, a new connection or an empty end marker.
struct EncodedFrame {
    uint32_t number = 0;
    bool independent = false;
    std::vector<uint8_t> data;
    uint32_t periodUs = 0;
    uint64_t connection = 0; // local generation, independent of sender's sequence numbers
    std::chrono::steady_clock::time_point arrived{};
};

} // namespace video

namespace net {
using Unit = video::EncodedFrame;
}
