#include "channel.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <cstring>
#include <future>
#include <memory>
#include <stdexcept>
#include <thread>

namespace hevc {
using std::runtime_error;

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
    static const auto av1 = enumerate(Codec::AV1);
    return codec == Codec::AV1 ? av1 : codec == Codec::AVC ? avc : hevc;
}

std::string backendVersion(Backend backend) {
    if (backend != Backend::HiSi) {
#ifdef WITH_FFMPEG
        if (backend.gpu() && !backend.supports() && !backend.supports(0, Codec::AVC) &&
            !backend.supports(0, Codec::AV1))
            throw runtime_error("No compatible video adapter selection");
        return ffmpegVersion();
#else
        throw runtime_error("FFmpeg disabled in this build");
#endif
    }
    return hisiVersion();
}

std::unique_ptr<Channel> makeChannel(const Sequence &s, const Options &opt, const Sink &sink,
                                     unsigned channel) {
    if (opt.backend == Backend::HiSi) return makeHiSi(s, opt, sink, channel);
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
    if (opt.backend == Backend::HiSi && s.codec != Codec::HEVC)
        throw runtime_error("HiSi SDK only supports H.265. Select FFmpeg for H.264 or AV1.");
    if (opt.backend == Backend::FFmpegPlain) {
        if (opt.jobs > 1 || opt.threads > 1)
            throw runtime_error("FFmpeg plain uses a single job and a single decoder thread");
        opt.jobs = opt.threads = 1;
    } else if (opt.backend.gpu()) {
        if (!opt.backend.supports(s.depth, s.codec)) throw runtime_error("Unsupported GPU selection or video profile");
        if (groups.size() < opt.backend.lanes()) throw runtime_error("Not enough independent picture groups");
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
