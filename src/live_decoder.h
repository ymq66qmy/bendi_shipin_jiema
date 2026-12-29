#pragma once
#include "channel.h"
#include "video_frame.h"

namespace video {
// Neither the recovery state machine nor the channel needs to know the
// transport, packet layout, buffering policy, UI window or rendering API.
enum class LiveEvent { Started, Skipped, Damaged, Ended };

class LiveDecoder {
    const hevc::Backend preferred_;
    hevc::Sink sink_;
    std::function<void(LiveEvent, const char *)> notify_;
    std::function<void()> beforeDecode_;
    uint64_t connection_ = 0;
    uint64_t expected_ = 0;
    hevc::Sequence sequence_;
    hevc::Backend backend_;
    std::unique_ptr<hevc::Channel> channel_;
    void damaged(const std::runtime_error &e);
    void drain();

public:
    LiveDecoder(hevc::Backend preferred, hevc::Sink sink,
                std::function<void(LiveEvent, const char *)> notify,
                std::function<void()> beforeDecode);
    LiveDecoder(const LiveDecoder &) = delete;
    LiveDecoder &operator=(const LiveDecoder &) = delete;
    const hevc::Sequence &sequence() const { return sequence_; }
    const hevc::Backend &backend() const { return backend_; }
    bool submit(const EncodedFrame &unit);
};
} // namespace video
