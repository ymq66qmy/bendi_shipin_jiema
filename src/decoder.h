#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace hevc {

enum class Codec { HEVC, AVC, AV1 };
inline const char *codecName(Codec codec) {
    return codec == Codec::AV1 ? "AV1" : codec == Codec::AVC ? "H.264" : "H.265";
}

struct Backend {
    enum Mode { HiSi, FFmpeg, FFmpegPlain, D3D11, Hybrid };
    Mode mode;
    std::vector<int> adapters; // unique DXGI indices, in enumeration order
    Backend(Mode m = HiSi) : mode(m) {}
    Backend(Mode m, int index) : mode(m), adapters{index} {}
    bool gpu() const { return mode == D3D11 || mode == Hybrid; }
    bool combined() const { return mode == Hybrid || adapters.size() > 1; }
    size_t lanes() const { return adapters.size() + (mode != D3D11); }
    bool supports(unsigned depth = 0, Codec codec = Codec::HEVC) const;
    bool operator==(const Backend &other) const { return mode == other.mode && adapters == other.adapters; }
    bool operator!=(const Backend &other) const { return !(*this == other); }
};

inline unsigned playbackThreads(const Backend &backend) {
    return backend == Backend::HiSi ? 2 : backend == Backend::FFmpeg ? 3 : 1;
}

struct GpuAdapter {
    int index;
    std::wstring id, name, vendor;
    uint64_t luid;
    bool main, main10, avc = false, av1 = false, av1_10 = false;
    bool supports(unsigned depth = 0, Codec codec = Codec::HEVC) const {
        if (codec == Codec::AV1) return depth == 10 ? av1_10 : depth == 8 ? av1 : av1 || av1_10;
        if (codec == Codec::AVC) return avc && (!depth || depth == 8);
        return depth == 10 ? main10 : depth == 8 ? main : main || main10;
    }
};
const std::vector<GpuAdapter> &gpuAdapters();
const std::vector<Backend> &gpuChoices(Codec codec = Codec::HEVC);
const GpuAdapter *gpuAdapter(int index);
const char *backendName(Backend backend);
std::string backendVersion(Backend backend);

struct Sequence {
    Codec codec = Codec::HEVC;
    unsigned width = 0, height = 0, depth = 0, references = 0;
    unsigned matrix = 2; // unspecified
    bool fullRange = false;
    double fps = 0;
    bool filmGrain = false; // AV1 sequence may require film grain synthesis
};

// One H.26x access unit or AV1 temporal unit per entry. IVF headers are stripped.
class Stream {
public:
    explicit Stream(const std::filesystem::path &path);
    Stream(const uint8_t *data, size_t bytes);
    size_t size() const { return offsets_.size() - 1; }
    size_t bytes() const { return bytes_; }
    size_t restart(size_t frame, Backend backend = Backend::HiSi) const;
    const std::vector<size_t> &groups(Backend backend = Backend::HiSi) const;
    const Sequence &sequence() const { return sequence_; }
    bool repeatable() const { return firstIndependent_; }
    const uint8_t *data(size_t i) const { return data_.get() + offsets_[i]; }
    size_t length(size_t i) const { return offsets_[i + 1] - offsets_[i]; }

private:
    void index();
    void indexAvc();
    void indexAv1();
    Sequence sequence_;
    bool firstIndependent_ = false;
    size_t bytes_;
    std::unique_ptr<uint8_t[]> data_;
    std::vector<size_t> offsets_;
    std::vector<size_t> groups_;
};

struct Options {
    unsigned jobs = 0;    // independent GOPs, 0 = auto
    unsigned threads = 0; // 0 = auto. HiSi: 1 single, 2 multi. FFmpeg: frame threads.
    Backend backend = Backend::HiSi;
    bool ordered = false; // serialize combined playback in display order
    std::chrono::steady_clock::time_point until{}; // continuous throughput test only
    unsigned gpuSessions = 1; // independent D3D11VA sessions per adapter
    bool gpuResident = false; // whole-stream benchmark with output kept on the GPU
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
    int adapter = -1;    // -1 for CPU
};

// Called in display order within a job. A frame is valid only during the call.
// False cancels decoding, e.g. on a new seek request.
using Sink = std::function<bool(const Picture &)>;
struct Result {
    int width = 0, height = 0;
    size_t frames = 0;
    double fps = 0;
    unsigned jobs = 0, threads = 0;
    size_t gpuFrames = 0;
};

Result decode(const Stream &stream, Options options, const Sink &sink = {},
              size_t start = 0);
} // namespace hevc
