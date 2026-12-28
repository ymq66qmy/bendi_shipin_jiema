#include "channel.h"
#include "sequence.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <fstream>
#include <future>
#include <memory>
#include <stdexcept>
#include <thread>

#include "ss_h265dec_api.h"

namespace hevc {
using std::runtime_error;

Stream::Stream(const std::filesystem::path &path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) throw runtime_error("Cannot open input file");
    const auto length = file.tellg();
    if (length <= 0) throw runtime_error("Empty or unreadable input");
    bytes_ = static_cast<size_t>(length);
    data_.reset(new uint8_t[bytes_]); // fread fills every byte, no preliminary zero fill
    if (!file.seekg(0).read(reinterpret_cast<char *>(data_.get()), length))
        throw runtime_error("Incomplete read");

    // Annex B: 00 00 [00] 01, two-byte NAL header, first_slice_segment_in_pic_flag.
    // Prefix SEI and repeated parameter sets belong to the following picture.
    const auto *base = data_.get();
    size_t begin = 0, parameter = 0;
    unsigned kind = 0;
    double vpsFps = 0;
    bool haveSlice = false;
    unsigned headers = 0;
    for (size_t i = 2; i + 3 < bytes(); ++i) {
        const auto *p = static_cast<const uint8_t *>(std::memchr(base + i, 1, bytes() - i - 3));
        if (!p) break;
        i = p - base;
        if (p[-1] || p[-2] || (p[1] & 128) || !(p[2] & 7)) continue;
        const size_t pos = i - (i >= 3 && !p[-3] ? 3 : 2);
        const unsigned type = p[1] >> 1;
        if (parameter) {
            if (pos <= parameter) throw runtime_error("Empty HEVC parameter set");
            if (kind == 32) {
                const auto rate = vpsRate(base + parameter, pos - parameter);
                if (!vpsFps) vpsFps = rate;
            } else {
                const auto s = parseSps(base + parameter, pos - parameter);
                if (!sequence_.width) sequence_ = s;
                if (!sequence_.fps) sequence_.fps = s.fps;
                sequence_.width = std::max(sequence_.width, s.width);
                sequence_.height = std::max(sequence_.height, s.height);
                sequence_.depth = std::max(sequence_.depth, s.depth);
                sequence_.references = std::max(sequence_.references, s.references);
            }
        }
        kind = type;
        parameter = type == 32 || type == 33 ? i + 3 : 0;
        const bool first = type < 32 && (p[3] & 128);
        const bool prefix = (type >= 32 && type <= 35) || type == 39;
        if (haveSlice && (first || prefix)) {
            begin = pos;
            headers = 0;
            haveSlice = false;
        }
        if (type >= 32 && type <= 34) headers |= 1u << (type - 32);
        if (!first) continue;
        // Only IDR pictures with their own VPS/SPS/PPS can start a fresh decoder.
        // CRA and dependent slices must stay with the preceding group.
        if (offsets_.empty() || ((type == 19 || type == 20) && headers == 7))
            groups_.push_back(offsets_.size());
        offsets_.push_back(begin);
        haveSlice = true;
    }
    if (offsets_.empty()) throw runtime_error("No HEVC picture start (check VPS/SPS/PPS and input format)");
    if (!sequence_.width) throw runtime_error("Missing HEVC SPS");
    // Prefer explicit VUI/VPS timing. HiSi may report 60000/1001 even
    // when the VPS has no timing, including on streams with 25 fps VUI.
    if (!sequence_.fps) sequence_.fps = vpsFps;
    offsets_.push_back(bytes());
}

const std::vector<size_t> &Stream::groups(Backend backend) const {
    // On all-intra input (record.h265) this SDK produces different pixels
    // after a channel restart even with identical VPS/SPS/PPS. Keep one
    // continuous history for both batch decoding and frame-accurate seeks.
    static const std::vector<size_t> continuous{0};
    return backend == Backend::HiSi && groups_.size() == size() ? continuous : groups_;
}

size_t Stream::restart(size_t frame, Backend backend) const {
    const auto &positions = groups(backend);
    return *std::prev(std::upper_bound(positions.begin(), positions.end(), frame));
}

const char *backendName(Backend backend) {
    if (backend.gpu()) return "FFmpeg D3D11VA";
    if (backend == Backend::FFmpegPlain) return "FFmpeg plain";
    return backend == Backend::HiSi ? "HiSi" : "FFmpeg";
}

#ifndef WITH_FFMPEG
const std::vector<GpuAdapter> &gpuAdapters() {
    static const std::vector<GpuAdapter> none;
    return none;
}
#endif

const GpuAdapter *gpuAdapter(int index) {
    for (const auto &gpu : gpuAdapters())
        if (gpu.index == index) return &gpu;
    return nullptr;
}

std::string backendVersion(Backend backend) {
    if (backend != Backend::HiSi) {
#ifdef WITH_FFMPEG
        if (backend.gpu()) {
            const auto *gpu = gpuAdapter(backend.adapter);
            if (!gpu || !gpu->supports()) throw runtime_error("No HEVC-capable D3D11 adapter selected");
        }
        return ffmpegVersion();
#else
        throw runtime_error("FFmpeg disabled in this build");
#endif
    }
    IVIDEO_ALG_VERSION_STRU version{};
    if (SS_H265D_GetVersion(&version) != IH265D_OK) return "unknown";
    version.cVersionChar[sizeof(version.cVersionChar) - 1] = 0;
    version.cReleaseTime[sizeof(version.cReleaseTime) - 1] = 0;
    return std::string(reinterpret_cast<char *>(version.cVersionChar)) + " (" +
           reinterpret_cast<char *>(version.cReleaseTime) + ")";
}

namespace {
void *allocate(UINT32, UINT32 bytes) { return std::malloc(bytes); }
void release(UINT32, void *p) { std::free(p); }
void logMessage(UINT32, IVIDEO_ALG_LOG_LEVEL, INT8 *, ...) {}

[[noreturn]] void fail(const char *where, INT32 code) {
    char msg[96];
    std::snprintf(msg, sizeof msg, "HiSi %s failed (0x%08x)", where, unsigned(code));
    throw runtime_error(msg);
}

class HiSi final : public Channel {
    IH265DEC_HANDLE handle = nullptr;
    IH265DEC_OUTARGS out{};

public:
    HiSi(const Sequence &s, unsigned channel, bool multi, const Sink &sink) : Channel(s, sink) {
        IH265D_INIT_PARAM init{};
        init.uiChannelID = channel;
        init.iMaxWidth = s.width;
        init.iMaxHeight = s.height;
        init.iMaxRefNum = s.references;
        init.uiBitDepth = s.depth;
        init.iMaxVPSNum = 16;
        init.iMaxSPSNum = 16;
        init.iMaxPPSNum = 64;
        init.eThreadType = multi ? IH265D_MULTI_THREAD : IH265D_SINGLE_THREAD;
        init.eOutputOrder = IH265D_DISPLAY_ORDER;
        init.MallocFxn = allocate;
        init.FreeFxn = release;
        init.LogFxn = logMessage;
        const auto rc = SS_H265D_Create(&handle, &init);
        if (rc != IH265D_OK) fail("SS_H265D_Create", rc);
    }

    ~HiSi() override { SS_H265D_Delete(handle); }

    bool submit(const Stream &stream, size_t index) override {
        const auto &s = sequence;
        const bool drain = index == stream.size();
        IH265DEC_INARGS in{};
        in.eDecodeMode = drain ? IH265D_DECODE_END : IH265D_DECODE;
        in.pStream = const_cast<UINT8 *>(stream.data(index));
        if (!drain) {
            if (stream.length(index) > UINT32_MAX) throw runtime_error("Oversize access unit");
            in.uiStreamLen = static_cast<UINT32>(stream.length(index));
            in.uiTimeStamp = index;
        }

        for (;;) {
            out.uiBytsConsumed = 0;
            out.eDecodeStatus = IH265D_STATUS_ERR_HANDLE;
            const auto rc = SS_H265D_DecodeFrame(handle, &in, &out);
            if (rc != IH265D_OK && rc != IH265D_NEED_MORE_BITS) fail("SS_H265D_DecodeFrame", rc);
            if (out.uiBytsConsumed > in.uiStreamLen) throw runtime_error("Invalid HiSi input offset");
            in.pStream += out.uiBytsConsumed;
            in.uiStreamLen -= out.uiBytsConsumed;
            if (out.eDecodeStatus == IH265D_STATUS_NEED_MORE_BITS) {
                if (drain || in.uiStreamLen) throw runtime_error("Incomplete HEVC access unit");
                return true;
            }
            if (out.eDecodeStatus == IH265D_STATUS_NO_PICTURE) {
                if (!drain) throw runtime_error("Missing decoded frames");
                return true;
            }
            if (out.eDecodeStatus != IH265D_STATUS_GETDISPLAY || out.bIsError)
                throw runtime_error("Invalid HiSi output picture");
            const auto w = out.uiDecWidth, h = out.uiDecHeight;
            if (!w || !h || w > s.width || h > s.height || out.uiYStride < w ||
                out.uiUVStride < (w + 1) / 2 || !out.pucOutYUV[0] || !out.pucOutYUV[1] ||
                !out.pucOutYUV[2] || out.uiBitDepthC != out.uiBitDepthY ||
                (out.uiBitDepthY != 8 && out.uiBitDepthY != 10))
                throw runtime_error("Invalid HiSi YUV format");
            Frame frame{{out.pucOutYUV[0], out.pucOutYUV[1], out.pucOutYUV[2]},
                        {out.uiYStride, out.uiUVStride, out.uiUVStride},
                        w, h, out.uiBitDepthY, s.matrix, s.fullRange};
            if (!display(frame)) return false;
        }
    }
};
} // namespace

Result decode(const Stream &stream, Options opt, const Sink &sink, size_t start) {
    if (start >= stream.size() || stream.restart(start, opt.backend) != start)
        throw runtime_error("Invalid starting picture");
    const auto &groups = stream.groups(opt.backend);
    const auto &s = stream.sequence();
    if (opt.backend == Backend::FFmpegPlain) {
        if (opt.jobs > 1 || opt.threads > 1)
            throw runtime_error("FFmpeg plain uses a single job and a single decoder thread");
        opt.jobs = opt.threads = 1;
    } else if (opt.backend.gpu()) {
        const auto *gpu = gpuAdapter(opt.backend.adapter);
        if (!gpu || !gpu->supports(s.depth)) throw runtime_error("GPU does not support this HEVC profile");
        if (opt.jobs > 1 || opt.threads > 1) throw runtime_error("GPU mode uses one decoder session");
        opt.jobs = opt.threads = 1;
    }
    const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
    if (start || (opt.threads && !opt.jobs)) opt.jobs = 1;
    if (!opt.jobs) {
        // Bound concurrent HiSi picture buffers on high-resolution streams.
        const size_t perChannel = (32u << 20) + size_t(s.width + 256) * (s.height + 256)
            * (s.depth > 8 ? 3 : 2) * (s.references + 8);
        const auto budget = std::max(1u, unsigned((1536u << 20) / perChannel));
        opt.jobs = std::min({cores, budget, 20u});
    }
    opt.jobs = static_cast<unsigned>(std::min<size_t>(opt.jobs, groups.size()));
    if (!opt.threads) {
        opt.threads = 1;
        if (opt.jobs == 1) {
            if (opt.backend == Backend::HiSi) opt.threads = 2;
            else if (stream.bytes() / stream.size() >= 4096) opt.threads = std::min(cores, 12u);
        }
    }

    // Each worker keeps its own channel across independent IDR groups.
    // Retain delayed output until the channel is fully drained at EOF.
    std::atomic_size_t next{opt.jobs};
    std::atomic_bool cancelled{false};
    auto worker = [&](unsigned channel) {
        std::unique_ptr<Channel> decoder;
        if (opt.backend == Backend::HiSi) {
            decoder = std::make_unique<HiSi>(s, channel, opt.threads == 2, sink);
        } else {
#ifdef WITH_FFMPEG
            decoder = makeFFmpeg(s, opt, sink);
#else
            throw runtime_error("FFmpeg disabled in this build");
#endif
        }
        size_t g = channel;
        for (;;) {
            const size_t first = opt.jobs == 1 ? start : groups[g];
            const size_t end = opt.jobs == 1 || g + 1 == groups.size() ? stream.size() : groups[g + 1];
            for (size_t i = first; i < end; ++i) {
                if (cancelled || !decoder->push(stream, i)) {
                    cancelled = true;
                    return decoder->result;
                }
            }
            if (opt.jobs == 1 || (g = next.fetch_add(1)) >= groups.size()) break;
        }
        if (!decoder->drain(stream)) cancelled = true;
        return decoder->result;
    };
    std::vector<std::future<Result>> tasks;
    for (unsigned i = 1; i < opt.jobs; ++i)
        tasks.push_back(std::async(std::launch::async, worker, i));
    Result result = worker(0);
    result.jobs = opt.jobs;
    result.threads = opt.threads;
    for (auto &task : tasks) result.frames += task.get().frames;
    return result;
}
} // namespace hevc
