#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <vector>

extern "C" {
#include <libavutil/frame.h>
}

namespace hevc {

// Each entry contains one complete access unit, including any prefix headers.
class Stream {
public:
    explicit Stream(const std::filesystem::path &path);
    size_t size() const { return offsets_.size() - 1; }
    size_t bytes() const { return bytes_; }
    size_t restart(size_t frame) const;
    const std::vector<size_t> &groups() const { return groups_; }
    const uint8_t *data(size_t i) const { return data_.get() + offsets_[i]; }
    size_t length(size_t i) const { return offsets_[i + 1] - offsets_[i]; }

private:
    size_t bytes_;
    std::unique_ptr<uint8_t[]> data_;
    std::vector<size_t> offsets_;
    std::vector<size_t> groups_;
};

struct Options {
    unsigned jobs = 0;    // independent GOPs, 0 = auto
    unsigned threads = 0; // FFmpeg frame threads per job, 0 = auto
    bool qsv = false;
};

struct Picture {
    const AVFrame &frame;
    size_t number;       // zero-based display order
    double fps;          // zero when the bitstream has no timing information
};

// Called in display order within a job. A frame is valid only during the call.
// False cancels decoding, e.g. on a new seek request.
using Sink = std::function<bool(const Picture &)>;
struct Result {
    int width = 0, height = 0;
    size_t frames = 0;
    double fps = 0;
    unsigned jobs = 0, threads = 0;
};

Result decode(const Stream &stream, Options options, const Sink &sink = {},
              size_t start = 0);
} // namespace hevc
