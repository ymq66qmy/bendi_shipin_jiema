#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace hevc {

struct Backend {
    enum Mode { HiSi, FFmpeg, FFmpegPlain, D3D11 };
    Mode mode;
    int adapter; // DXGI index, only for D3D11
    constexpr Backend(Mode m = HiSi, int index = -1) : mode(m), adapter(index) {}
    bool gpu() const { return mode == D3D11; }
    bool operator==(Backend other) const { return mode == other.mode && adapter == other.adapter; }
    bool operator!=(Backend other) const { return !(*this == other); }
};

struct GpuAdapter {
    int index;
    std::wstring id, name, vendor;
    uint64_t luid;
    bool main, main10;
    bool supports(unsigned depth = 0) const {
        return depth == 10 ? main10 : depth == 8 ? main : main || main10;
    }
};
const std::vector<GpuAdapter> &gpuAdapters();
const GpuAdapter *gpuAdapter(int index);
const char *backendName(Backend backend);
std::string backendVersion(Backend backend);

struct Sequence {
    unsigned width = 0, height = 0, depth = 0, references = 0;
    unsigned matrix = 2; // unspecified
    bool fullRange = false;
    double fps = 0;
};

// Each entry contains one complete access unit, including any prefix headers.
class Stream {
public:
    explicit Stream(const std::filesystem::path &path);
    size_t size() const { return offsets_.size() - 1; }
    size_t bytes() const { return bytes_; }
    size_t restart(size_t frame, Backend backend = Backend::HiSi) const;
    const std::vector<size_t> &groups(Backend backend = Backend::HiSi) const;
    const Sequence &sequence() const { return sequence_; }
    const uint8_t *data(size_t i) const { return data_.get() + offsets_[i]; }
    size_t length(size_t i) const { return offsets_[i + 1] - offsets_[i]; }

private:
    Sequence sequence_;
    size_t bytes_;
    std::unique_ptr<uint8_t[]> data_;
    std::vector<size_t> offsets_;
    std::vector<size_t> groups_;
};

struct Options {
    unsigned jobs = 0;    // independent GOPs, 0 = auto
    unsigned threads = 0; // 0 = auto. HiSi: 1 single, 2 multi. FFmpeg: frame threads.
    Backend backend = Backend::HiSi;
};

struct Frame {
    const uint8_t *planes[3];
    unsigned stride[3]; // samples, including padding
    unsigned width, height, depth, matrix;
    bool fullRange;
};

struct Picture {
    const Frame &frame;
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
