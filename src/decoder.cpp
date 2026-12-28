#include "decoder.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <fstream>
#include <future>
#include <memory>
#include <stdexcept>
#include <thread>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
}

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
    size_t begin = 0;
    bool haveSlice = false;
    unsigned headers = 0;
    for (size_t i = 2; i + 3 < bytes(); ++i) {
        const auto *p = static_cast<const uint8_t *>(std::memchr(base + i, 1, bytes() - i - 3));
        if (!p) break;
        i = p - base;
        if (p[-1] || p[-2] || (p[1] & 128) || !(p[2] & 7)) continue;
        const size_t pos = i - (i >= 3 && !p[-3] ? 3 : 2);
        const unsigned type = p[1] >> 1;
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
    offsets_.push_back(bytes());
}

size_t Stream::restart(size_t frame) const {
    return *std::prev(std::upper_bound(groups_.begin(), groups_.end(), frame));
}

namespace {
void check(int code) {
    if (code >= 0) return;
    char message[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(code, message, sizeof(message));
    throw runtime_error(message);
}

template<class T, void (*Free)(T **)>
struct Deleter {
    void operator()(T *p) const { Free(&p); }
};

class Decoder {
    std::unique_ptr<AVCodecContext, Deleter<AVCodecContext, avcodec_free_context>> ctx;
    std::unique_ptr<AVPacket, Deleter<AVPacket, av_packet_free>> packet{av_packet_alloc()};
    std::unique_ptr<AVFrame, Deleter<AVFrame, av_frame_free>> frame{av_frame_alloc()};

public:
    explicit Decoder(Options opt) {
        const auto *codec = avcodec_find_decoder_by_name(opt.qsv ? "hevc_qsv" : "hevc");
        if (!codec) throw runtime_error("Requested HEVC decoder unavailable");
        ctx.reset(avcodec_alloc_context3(codec));
        if (!ctx || !packet || !frame) throw std::bad_alloc();
        ctx->thread_count = opt.threads;
        ctx->pkt_timebase = {1, 90000};
        ctx->thread_type = FF_THREAD_FRAME;
        ctx->err_recognition = AV_EF_EXPLODE;
        if (opt.qsv) check(av_opt_set_int(ctx->priv_data, "async_depth", 8, 0));
        check(avcodec_open2(ctx.get(), codec, nullptr));
    }

    bool run(const Stream &stream, size_t begin, size_t end, const Sink &sink, Result &total) {
        size_t number = begin;
        for (size_t i = begin; i <= end; ++i) {
            if (i != end) {
                const size_t n = stream.length(i);
                if (n > INT_MAX - AV_INPUT_BUFFER_PADDING_SIZE) throw runtime_error("Oversize access unit");
                // av_new_packet supplies zero padding and keeps in-flight packets alive.
                check(av_new_packet(packet.get(), static_cast<int>(n)));
                std::memcpy(packet->data, stream.data(i), n);
                check(avcodec_send_packet(ctx.get(), packet.get()));
                av_packet_unref(packet.get());
            } else {
                check(avcodec_send_packet(ctx.get(), nullptr)); // drain delayed and reordered frames
            }
            for (;;) {
                const int code = avcodec_receive_frame(ctx.get(), frame.get());
                if (code == AVERROR(EAGAIN) || code == AVERROR_EOF) break;
                check(code);
                if (frame->decode_error_flags || (frame->flags & AV_FRAME_FLAG_CORRUPT))
                    throw runtime_error("Corrupt HEVC picture");
                if (number >= end) throw runtime_error("Unexpected output picture");
                const auto rate = ctx->framerate;
                const double fps = rate.num > 0 && rate.den > 0 ? av_q2d(rate) : 0;
                if (!total.frames) {
                    total.width = frame->width;
                    total.height = frame->height;
                    total.fps = fps;
                }
                ++total.frames;
                if (sink && !sink({*frame, number, fps})) return false;
                ++number;
            }
        }
        if (number != end) throw runtime_error("Missing decoded frames (incomplete or unsupported stream)");
        return true;
    }

    void reset() { avcodec_flush_buffers(ctx.get()); }
};
} // namespace

Result decode(const Stream &stream, Options opt, const Sink &sink, size_t start) {
    if (start >= stream.size() || stream.restart(start) != start)
        throw runtime_error("Invalid starting picture");
    const auto &groups = stream.groups();
    const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
    if (opt.qsv || start) opt.jobs = 1;
    if (!opt.jobs) opt.jobs = opt.threads ? 1 : std::min(cores, 20u);
    opt.jobs = static_cast<unsigned>(std::min<size_t>(opt.jobs, groups.size()));
    if (opt.qsv) opt.threads = 1;
    // Small pictures in a single prediction chain cost less than dispatching
    // and synchronizing a pool of frame threads.
    if (!opt.threads) {
        const bool small = stream.bytes() / stream.size() < 4096;
        opt.threads = opt.jobs == 1 && !small ? std::min(cores, 12u) : 1;
    }
    Result result{};
    result.jobs = opt.jobs;
    result.threads = opt.threads;
    if (opt.jobs == 1) {
        Decoder(opt).run(stream, start, stream.size(), sink, result);
        return result;
    }

    // Workers claim the next independent group as they finish. The first group
    // is assigned to worker 0 so its metadata always describes the first frame.
    std::atomic_size_t next{opt.jobs};
    std::atomic_bool cancelled{false};
    auto worker = [&](size_t g) {
        Result local{};
        Decoder decoder(opt);
        while (g < groups.size() && !cancelled.load()) {
            size_t end = g + 1 < groups.size() ? groups[g + 1] : stream.size();
            if (!decoder.run(stream, groups[g], end, sink, local)) {
                cancelled = true;
                break;
            }
            g = next.fetch_add(1);
            if (g < groups.size()) decoder.reset();
        }
        return local;
    };
    std::vector<std::future<Result>> tasks;
    for (unsigned i = 1; i < opt.jobs; ++i)
        tasks.push_back(std::async(std::launch::async, worker, i));
    Result first = worker(0);
    result.width = first.width;
    result.height = first.height;
    result.fps = first.fps;
    result.frames = first.frames;
    for (auto &task : tasks) result.frames += task.get().frames;
    return result;
}
} // namespace hevc
