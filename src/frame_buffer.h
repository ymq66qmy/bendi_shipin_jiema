#pragma once
#include "video_frame.h"
#include <array>

namespace net {
// One bounded ring of compressed frames. Its clock operates independently of
// the UI and can be exercised with synthetic arrival/departure times.
class FrameBuffer {
    using Clock = std::chrono::steady_clock;
    static constexpr size_t capacity = 60, byteLimit = 32u << 20;
    std::array<Unit, capacity> slots_{};
    size_t head_ = 0, count_ = 0, bytes_ = 0;
    Clock::time_point due_{};
    bool needKey_ = false;
    const Unit &at(size_t n) const { return slots_[(head_ + n) % capacity]; }
public:
    size_t size() const { return count_; }
    size_t bytes() const { return bytes_; }
    bool waitingAfterDrop() const { return needKey_; }
    size_t clear();
    size_t push(Unit unit, Clock::time_point now);
    Clock::time_point readyAt(Clock::time_point now) const;
    Unit pop(Clock::time_point now);
};
} // namespace net
