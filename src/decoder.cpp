#include "channel.h"
#include "sequence.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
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
    // Annex B parser lookahead (AV_INPUT_BUFFER_PADDING_SIZE).
    data_.reset(new uint8_t[bytes_ + 64]);
    std::memset(data_.get() + bytes_, 0, 64);
    if (!file.seekg(0).read(reinterpret_cast<char *>(data_.get()), length))
        throw runtime_error("Incomplete read");
    index();
}

Stream::Stream(const uint8_t *data, size_t bytes) : bytes_(bytes) {
    if (!data || !bytes || bytes > SIZE_MAX - 64) throw runtime_error("Invalid input buffer");
    data_.reset(new uint8_t[bytes + 64]);
    std::memcpy(data_.get(), data, bytes);
    std::memset(data_.get() + bytes, 0, 64);
    index();
}

void Stream::index() {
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
        // An H.264 SPS has nal_ref_idc != 0 and nal_unit_type 7. Detect
        // parameter sets in the stream, independent of the file extension.
        if (!p[-1] && !p[-2] && !sequence_.width && !parameter && offsets_.empty() &&
            (p[1] & 0x9f) == 7 && (p[1] & 0x60)) {
#ifdef WITH_FFMPEG
            indexAvc();
            return;
#else
            throw runtime_error("H.264 requires FFmpeg");
#endif
        }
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
        const bool independent = (type == 19 || type == 20) && headers == 7;
        if (offsets_.empty()) firstIsIdr_ = independent;
        if (offsets_.empty() || independent)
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
    if (backend.mode == Backend::Hybrid) return "FFmpeg CPU + D3D11VA";
    if (backend.adapters.size() > 1) return "FFmpeg multi-GPU";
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

bool Backend::supports(unsigned depth, Codec codec) const {
    if (mode == HiSi) return codec == Codec::HEVC;
    if (!gpu()) return true;
    bool main = true, main10 = true;
    int previous = -1;
    for (int index : adapters) {
        const auto *device = gpuAdapter(index);
        if (!device || index <= previous) return false;
        previous = index;
        main &= device->supports(8, codec);
        main10 &= device->supports(10, codec);
    }
    return !adapters.empty() && (depth == 8 ? main : depth == 10 ? main10 : main || main10);
}

const std::vector<Backend> &gpuChoices(Codec codec) {
    auto enumerate = [](Codec format) {
        std::vector<Backend> list;
        Backend all(Backend::D3D11);
        for (const auto &gpu : gpuAdapters()) {
            list.emplace_back(Backend::D3D11, gpu.index);
            if (gpu.supports(0, format)) all.adapters.push_back(gpu.index);
        }
        // Keep large workstations usable without building an exponential menu.
        // Explicit --adapter arguments can always select an arbitrary subset.
        const auto count = all.adapters.size();
        const size_t limit = count > 10 ? 2 : count;
        auto add = [&](Backend selection) {
            if (!selection.supports(0, format)) return;
            if (selection.adapters.size() > 1) list.push_back(selection);
            selection.mode = Backend::Hybrid;
            list.push_back(selection);
        };
        Backend selection(Backend::D3D11);
        auto combinations = [&](auto &self, size_t first, size_t need) -> void {
            if (!need) return add(selection);
            for (size_t i = first; i + need <= count; ++i) {
                selection.adapters.push_back(all.adapters[i]);
                self(self, i + 1, need - 1);
                selection.adapters.pop_back();
            }
        };
        for (size_t n = 1; n <= limit; ++n) combinations(combinations, 0, n);
        if (count > limit) add(all);
        return list;
    };
    static const auto hevc = enumerate(Codec::HEVC);
    static const auto avc = enumerate(Codec::AVC);
    return codec == Codec::AVC ? avc : hevc;
}

std::string backendVersion(Backend backend) {
    if (backend != Backend::HiSi) {
#ifdef WITH_FFMPEG
        if (backend.gpu() && !backend.supports() && !backend.supports(0, Codec::AVC))
            throw runtime_error("No compatible video adapter selection");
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

    bool submit(const uint8_t *data, size_t bytes, size_t index) override {
        const auto &s = sequence;
        const bool drain = !bytes;
        IH265DEC_INARGS in{};
        in.eDecodeMode = drain ? IH265D_DECODE_END : IH265D_DECODE;
        in.pStream = const_cast<UINT8 *>(data);
        if (!drain) {
            if (bytes > UINT32_MAX) throw runtime_error("Oversize access unit");
            in.uiStreamLen = static_cast<UINT32>(bytes);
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

std::unique_ptr<Channel> makeChannel(const Sequence &s, const Options &opt, const Sink &sink,
                                     unsigned channel) {
    if (opt.backend == Backend::HiSi) {
        if (s.codec != Codec::HEVC) throw runtime_error("H.264 requires FFmpeg");
        return std::make_unique<HiSi>(s, channel, opt.threads == 2, sink);
    }
#ifdef WITH_FFMPEG
    if (opt.backend.combined() || !opt.backend.supports(s.depth, s.codec))
        throw runtime_error("Expected a single compatible decoder");
    return makeFFmpeg(s, opt, sink);
#else
    throw runtime_error("FFmpeg disabled in this build");
#endif
}

Result decode(const Stream &stream, Options opt, const Sink &sink, size_t start) {
    const auto &groups = stream.groups(opt.backend);
    const auto &s = stream.sequence();
    const auto first = std::lower_bound(groups.begin(), groups.end(), start);
    if (first == groups.end() || *first != start) throw runtime_error("Invalid starting picture");
    const size_t firstGroup = size_t(first - groups.begin());
    const size_t remaining = groups.size() - firstGroup;
    const bool hybrid = opt.backend.mode == Backend::Hybrid;
    if (!opt.gpuSessions || opt.gpuSessions > 4 ||
        (opt.gpuSessions > 1 && (opt.backend.mode != Backend::D3D11 || opt.ordered)))
        throw runtime_error("Multiple GPU sessions require unordered D3D11VA decoding");
    if (opt.gpuResident && (opt.backend.mode != Backend::D3D11 || sink ||
                            opt.until != std::chrono::steady_clock::time_point{}))
        throw runtime_error("GPU-resident output requires a whole-stream benchmark without a pixel sink");
    if (opt.backend == Backend::HiSi && s.codec == Codec::AVC)
        throw runtime_error("HiSi SDK only supports H.265. Select FFmpeg for H.264.");
    if (opt.backend == Backend::FFmpegPlain) {
        if (opt.jobs > 1 || opt.threads > 1)
            throw runtime_error("FFmpeg plain uses a single job and a single decoder thread");
        opt.jobs = opt.threads = 1;
    } else if (opt.backend.gpu()) {
        if (!opt.backend.supports(s.depth, s.codec)) throw runtime_error("Unsupported GPU selection or video profile");
        if (groups.size() < opt.backend.lanes()) throw runtime_error("Not enough independent IDR groups");
        if (opt.jobs > 1 || opt.threads > 1) throw runtime_error("GPU and hybrid parallelism is automatic");
        opt.jobs = opt.ordered || !hybrid ? unsigned(opt.backend.lanes()) * opt.gpuSessions : 0;
        opt.threads = 1;
    } else if (start || (opt.threads && !opt.jobs)) opt.jobs = 1;

    const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
    if (!opt.jobs) {
        const size_t perChannel = (32u << 20) + size_t(s.width + 256) * (s.height + 256)
            * (s.depth > 8 ? 3 : 2) * (s.references + 8);
        const auto budget = std::max(1u, unsigned((1536u << 20) / perChannel));
        opt.jobs = std::max(unsigned(opt.backend.lanes()), std::min({cores, budget, 20u}));
    }
    opt.jobs = static_cast<unsigned>(std::min<size_t>(opt.jobs, remaining));
    if (!opt.threads) {
        opt.threads = 1;
        if (opt.jobs == 1) {
            if (opt.backend == Backend::HiSi) opt.threads = 2;
            else if (stream.bytes() / stream.size() >= 4096) opt.threads = std::min(cores, 12u);
        }
    }

    using Clock = std::chrono::steady_clock;
    const bool timed = opt.until != Clock::time_point{};
    // A fresh, self-contained IDR lets the next pass begin on an idle worker
    // without draining/reopening every decoder at the file boundary.
    const bool repeat = timed && !start && stream.repeatable() && opt.backend != Backend::HiSi;
    if (timed && opt.ordered) throw runtime_error("Ordered playback cannot loop a timed workload");
    std::atomic_size_t next{firstGroup + opt.jobs};
    std::atomic_bool cancelled{false};
    std::mutex mutex;
    std::condition_variable ready;
    size_t expected = start;
    auto cancel = [&] {
        std::lock_guard lock(mutex);
        cancelled = true;
        ready.notify_all();
    };
    // A later worker holds its own AVFrame until the previous group has
    // been delivered. No unbounded reorder buffer or extra pixel copy.
    const Sink ordered = [&](const Picture &picture) {
        std::unique_lock lock(mutex);
        ready.wait(lock, [&] { return cancelled || picture.number <= expected; });
        if (cancelled) return false;
        if (picture.number != expected) throw runtime_error("Duplicate decoded picture");
        if (!sink(picture)) cancelled = true;
        ++expected;
        ready.notify_all();
        return !cancelled;
    };
    const Sink &output = opt.ordered && opt.jobs > 1 && sink ? ordered : sink;
    auto worker = [&](unsigned channel) -> Result {
        auto local = opt;
        if (opt.backend.gpu()) {
            // Start playback immediately on the CPU while D3D11 opens.
            if (hybrid && (!channel || channel > opt.backend.adapters.size()))
                local.backend = Backend::FFmpeg;
            else
                local.backend = Backend(Backend::D3D11,
                    opt.backend.adapters[(channel - unsigned(hybrid)) % opt.backend.adapters.size()]);
        }
        auto decoder = makeChannel(s, local, output, channel);
        for (size_t job = firstGroup + channel; ; job = next.fetch_add(1)) {
            if (!repeat && job >= groups.size()) break;
            const size_t g = job % groups.size();
            const size_t end = g + 1 == groups.size() ? stream.size() : groups[g + 1];
            for (size_t i = groups[g]; i < end; ++i) {
                if (cancelled || (timed && Clock::now() >= opt.until) ||
                    !decoder->push(stream.data(i), stream.length(i), i)) {
                    cancel();
                    return decoder->result;
                }
            }
        }
        if (!cancelled && !decoder->drain()) cancel();
        return decoder->result;
    };
    auto guarded = [&](unsigned channel) {
        try { return worker(channel); }
        catch (...) { cancel(); throw; }
    };
    std::vector<std::future<Result>> tasks;
    tasks.reserve(opt.jobs - 1);
    try {
        for (unsigned i = 1; i < opt.jobs; ++i)
            tasks.push_back(std::async(std::launch::async, guarded, i));
    } catch (...) {
        cancel();
        throw;
    }
    Result result = guarded(0);
    result.jobs = opt.jobs;
    result.threads = opt.threads;
    for (auto &task : tasks) {
        const auto part = task.get();
        result.frames += part.frames;
        result.gpuFrames += part.gpuFrames;
    }
    return result;
}
} // namespace hevc
