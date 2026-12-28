#pragma once
#include "decoder.h"
#include <deque>
#include <stdexcept>

namespace hevc {

// Both backends may delay and reorder pictures. Number each output in display
// order within the sequence of independent groups claimed by this channel.
class Channel {
    std::deque<size_t> pending_;
    const Sink &sink_;
    const int adapter_;
    virtual bool submit(const Stream &stream, size_t index) = 0;

protected:
    const Sequence &sequence;
    bool display(const Frame &frame) {
        if (pending_.empty()) throw std::runtime_error("Unexpected output picture");
        const auto number = pending_.front();
        pending_.pop_front();
        if (!result.frames) {
            result.width = frame.width;
            result.height = frame.height;
            result.fps = sequence.fps;
        }
        ++result.frames;
        if (adapter_ >= 0) ++result.gpuFrames;
        return !sink_ || sink_({frame, number, sequence.fps, adapter_});
    }

public:
    Result result{};
    Channel(const Sequence &s, const Sink &sink, int adapter = -1)
        : sink_(sink), adapter_(adapter), sequence(s) {}
    Channel(const Channel &) = delete;
    virtual ~Channel() = default;

    bool push(const Stream &stream, size_t index) {
        pending_.push_back(index);
        return submit(stream, index);
    }
    bool drain(const Stream &stream) {
        if (!submit(stream, stream.size())) return false;
        if (!pending_.empty()) throw std::runtime_error("Missing decoded frames");
        return true;
    }
};

#ifdef WITH_FFMPEG
std::unique_ptr<Channel> makeFFmpeg(const Sequence &s, const Options &options, const Sink &sink);
std::string ffmpegVersion();
#endif
} // namespace hevc
