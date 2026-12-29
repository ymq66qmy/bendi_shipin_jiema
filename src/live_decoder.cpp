#include "live_decoder.h"
#include "av1_units.h"
#include <utility>

namespace video {
namespace {
// A missing key flag is recoverable when the payload itself contains
// parameter sets. Stream::repeatable verifies the random access point below.
bool parameterSets(const std::vector<uint8_t> &data) {
    if (av1::startsObu(data.data(), data.size())) return av1::hasSequenceHeader(data.data(), data.size());
    for (size_t i = 2; i + 1 < data.size(); ++i) {
        if (data[i] != 1 || data[i - 1] || data[i - 2]) continue;
        const auto nal = data[i + 1];
        if ((nal >> 1) == 32 || ((nal & 0x9f) == 7 && (nal & 0x60))) return true;
    }
    return false;
}

bool sameFormat(const hevc::Sequence &a, const hevc::Sequence &b) {
    return a.codec == b.codec && a.width == b.width && a.height == b.height &&
           a.depth == b.depth && a.references == b.references && a.fps == b.fps &&
           a.filmGrain == b.filmGrain && a.matrix == b.matrix && a.fullRange == b.fullRange;
}
} // namespace

std::optional<hevc::Sequence> independentSequence(const EncodedFrame &unit, bool searching) {
    if (!unit.independent && !(searching && parameterSets(unit.data))) return {};
    hevc::Stream first(unit.data.data(), unit.data.size());
    if (first.size() != 1 || !first.repeatable())
        throw std::runtime_error("Expected one independent picture with sequence headers");
    return first.sequence();
}

LiveDecoder::LiveDecoder(hevc::Backend preferred, hevc::Sink sink,
                         std::function<void(LiveEvent, const char *)> notify,
                         std::function<void()> beforeDecode)
    : preferred_(std::move(preferred)), sink_(std::move(sink)), notify_(std::move(notify)),
      beforeDecode_(std::move(beforeDecode)) {}

void LiveDecoder::damaged(const std::runtime_error &error) {
    channel_.reset();
    notify_(LiveEvent::Damaged, error.what());
}

void LiveDecoder::drain() {
    if (!channel_) return;
    beforeDecode_();
    try { channel_->drain(); }
    catch (const std::runtime_error &e) { damaged(e); }
    channel_.reset();
}

bool LiveDecoder::submit(const EncodedFrame &unit) {
    if (connection_ != unit.connection) {
        channel_.reset(); // never release old delayed pictures into a new session
        connection_ = unit.connection;
    }
    if (unit.data.empty()) {
        drain();
        notify_(LiveEvent::Ended, nullptr);
        return true;
    }
    if (channel_ && unit.number != expected_) drain();
    try {
        if (auto first = independentSequence(unit, !channel_)) {
            if (channel_ && !sameFormat(sequence_, *first)) drain();
            if (!channel_) {
                sequence_ = *first;
                backend_ = preferred_;
                if (backend_.combined() || !backend_.supports(sequence_.depth, sequence_.codec) ||
                    (backend_.gpu() && sequence_.filmGrain))
                    backend_ = hevc::Backend::FFmpeg;
                channel_ = hevc::makeChannel(sequence_, {1, hevc::playbackThreads(backend_), backend_}, sink_);
                notify_(LiveEvent::Started, nullptr);
            }
        }
        if (!channel_) {
            notify_(LiveEvent::Skipped, nullptr);
            return true;
        }
        expected_ = uint64_t(unit.number) + 1;
        beforeDecode_();
        if (!channel_->push(unit.data.data(), unit.data.size(), unit.number)) return false;
        if (channel_->pending() > 64) throw std::runtime_error("No decoder output");
    } catch (const std::runtime_error &e) {
        damaged(e);
    }
    return true;
}
} // namespace video
