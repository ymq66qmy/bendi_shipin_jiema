#include "frame_buffer.h"
#include <algorithm>

namespace net {
using namespace std::chrono_literals;

size_t FrameBuffer::clear() {
    const auto removed = count_;
    while (count_) pop({});
    needKey_ = false;
    due_ = {};
    return removed;
}

size_t FrameBuffer::push(Unit unit, Clock::time_point now) {
    if (unit.data.empty() || unit.data.size() > byteLimit) {
        needKey_ = true;
        return 1;
    }
    if (needKey_ && !unit.independent) return 1;
    needKey_ = false;
    size_t dropped = 0;
    const bool full = count_ == capacity || bytes_ + unit.data.size() > byteLimit;
    if (full || (count_ && now - at(0).arrived > 500ms)) {
        // Keep the newest decodable suffix. Dropping just a P/B frame would
        // leave a chain of dependent frames at the front of the queue.
        size_t keepFrom = count_;
        if (!unit.independent) {
            while (keepFrom && !at(keepFrom - 1).independent) --keepFrom;
            if (keepFrom) --keepFrom;
        }
        if (full || keepFrom) {
            while (dropped < keepFrom) {
                pop(now);
                ++dropped;
            }
            due_ = {};
            if (count_ == capacity || bytes_ + unit.data.size() > byteLimit) {
                dropped += clear();
                needKey_ = !unit.independent;
                if (needKey_) return dropped + 1;
            }
        }
    }
    unit.arrived = now;
    if (!count_ && now > due_ + 30ms) due_ = {};
    bytes_ += unit.data.size();
    slots_[(head_ + count_) % capacity] = std::move(unit);
    ++count_;
    return dropped;
}

FrameBuffer::Clock::time_point FrameBuffer::readyAt(Clock::time_point now) const {
    if (!count_) return Clock::time_point::max();
    // Prime for short bursts and after starvation. Never require a minimum
    // frame count: even one frame of a very slow stream must be released.
    if (count_ >= 16 || now - at(0).arrived >= 200ms) return now;
    if (due_ == Clock::time_point{}) return at(0).arrived + 60ms;
    return due_;
}

Unit FrameBuffer::pop(Clock::time_point now) {
    Unit unit = std::move(slots_[head_]);
    head_ = (head_ + 1) % capacity;
    --count_;
    bytes_ -= unit.data.size();
    // Limit pacing delays, compensate for scheduler jitter and accelerate
    // slightly when the buffer grows. No polling while the sender is idle.
    auto period = std::chrono::microseconds(std::min(unit.periodUs, 100000u));
    if (count_ >= 8 || now - unit.arrived > 120ms) period = period * 3 / 4;
    if (due_ == Clock::time_point{} || now > due_ + period || due_ > now) due_ = now;
    due_ += period;
    return unit;
}
} // namespace net
