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
    // A zero-length submission flushes delayed pictures.
    virtual bool submit(const uint8_t *data, size_t bytes, size_t index) = 0;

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
    size_t pending() const { return pending_.size(); }

    bool push(const uint8_t *data, size_t bytes, size_t index) {
        if (!bytes) throw std::runtime_error("Empty access unit");
        pending_.push_back(index);
        return submit(data, bytes, index);
    }
    bool drain() {
        static const uint8_t padding[64]{};
        if (!submit(padding, 0, 0)) return false;
        if (!pending_.empty()) throw std::runtime_error("Missing decoded frames");
        return true;
    }
};

// The sequence and output callback must outlive the channel.
std::unique_ptr<Channel> makeChannel(const Sequence &s, const Options &options, const Sink &sink,
                                     unsigned channel = 0);

std::unique_ptr<Channel> makeHiSi(const Sequence &s, const Options &options, const Sink &sink,
                                   unsigned channel);
std::string hisiVersion();

#ifdef WITH_FFMPEG
std::unique_ptr<Channel> makeFFmpeg(const Sequence &s, const Options &options, const Sink &sink);
std::string ffmpegVersion();
#endif
} // namespace hevc
