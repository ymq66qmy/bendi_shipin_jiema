#include "playback.h"
#include "decoder.h"

#include <chrono>
#include <stdexcept>

extern "C" {
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

namespace {
using Clock = std::chrono::steady_clock;

struct Converter {
    SwsContext *context = nullptr;
    ~Converter() { sws_freeContext(context); }

    void render(const AVFrame &in, Surface &out) {
        const int w = in.width, h = in.height;
        const auto format = static_cast<AVPixelFormat>(in.format);
        context = sws_getCachedContext(context, w, h, format, w, h, AV_PIX_FMT_BGRA,
                                       SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (!context) throw std::runtime_error("Unsupported pixel format");
        int matrix = SWS_CS_ITU601;
        if (in.colorspace == AVCOL_SPC_BT709 ||
            (in.colorspace == AVCOL_SPC_UNSPECIFIED && h >= 720)) matrix = SWS_CS_ITU709;
        if (in.colorspace == AVCOL_SPC_BT2020_NCL) matrix = SWS_CS_BT2020;
        const auto *coeff = sws_getCoefficients(matrix);
        sws_setColorspaceDetails(context, coeff, in.color_range == AVCOL_RANGE_JPEG,
                                 coeff, 1, 0, 1 << 16, 1 << 16);
        const size_t size = static_cast<size_t>(w) * h * 4 + 64;
        if (out.capacity < size) {
            out.pixels.reset(new unsigned char[size]);
            out.capacity = size;
        }
        unsigned char *planes[] = {out.pixels.get(), nullptr, nullptr, nullptr};
        int stride[] = {w * 4, 0, 0, 0};
        if (sws_scale(context, in.data, in.linesize, 0, h, planes, stride) != h)
            throw std::runtime_error("Color conversion failed");
        out.width = w;
        out.height = h;
        auto *desc = av_pix_fmt_desc_get(format);
        out.depth = desc->comp[0].depth;
        const std::string name(desc->name);
        out.format.assign(name.begin(), name.end());
    }
};
} // namespace

Playback::Playback(HWND window) : window_(window), worker_(&Playback::run, this) {}

Playback::~Playback() {
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    changed_.notify_one();
    worker_.join();
}

void Playback::request(const std::filesystem::path &path, size_t target, bool reopen) {
    std::lock_guard lock(mutex_);
    path_ = path;
    target_ = target;
    reopen_ = reopen_ || reopen;
    ++generation_;
    error_.clear();
    while (!pending_.empty()) {
        spare_.push_back(std::move(pending_.front()));
        pending_.pop_front();
    }
    changed_.notify_one();
}

bool Playback::take(std::unique_ptr<Surface> &current) {
    std::lock_guard lock(mutex_);
    if (pending_.empty()) return false;
    if (current) spare_.push_back(std::move(current));
    current = std::move(pending_.front());
    pending_.pop_front();
    changed_.notify_one();
    return true;
}

std::string Playback::error() {
    std::lock_guard lock(mutex_);
    return error_;
}

void Playback::run() {
    unsigned long long active = 0;
    std::unique_ptr<hevc::Stream> stream;
    std::filesystem::path loaded;
    Converter converter;
    for (;;) {
        std::unique_lock lock(mutex_);
        changed_.wait(lock, [&] { return quit_ || generation_ != active; });
        if (quit_) return;
        active = generation_;
        const auto path = path_;
        const auto target = target_;
        const bool reload = reopen_;
        reopen_ = false;
        lock.unlock();
        try {
            if (reload || !stream || path != loaded) {
                stream.reset();
                stream = std::make_unique<hevc::Stream>(path);
                loaded = path;
            }
            size_t decoded = 0;
            double decodeMs = 0;
            auto start = Clock::now();
            auto consume = [&](const hevc::Picture &picture) {
                decodeMs += std::chrono::duration<double, std::milli>(Clock::now() - start).count();
                ++decoded;
                std::unique_lock guard(mutex_);
                auto cancelled = [&] { return quit_ || active != generation_; };
                if (cancelled()) return false;
                if (picture.number >= target) {
                    changed_.wait(guard, [&] { return cancelled() || pending_.size() < 3; });
                    if (cancelled()) return false;
                    std::unique_ptr<Surface> frame;
                    if (!spare_.empty()) {
                        frame = std::move(spare_.back());
                        spare_.pop_back();
                    }
                    guard.unlock();
                    if (!frame) frame = std::make_unique<Surface>();
                    converter.render(picture.frame, *frame);
                    frame->index = picture.number;
                    frame->total = stream->size();
                    frame->bytes = stream->bytes();
                    frame->fps = picture.fps;
                    frame->decoded = decoded;
                    frame->decodeMs = decodeMs;
                    guard.lock();
                    if (cancelled()) return false;
                    pending_.push_back(std::move(frame));
                    if (pending_.size() == 1) PostMessageW(window_, ready, 0, 0);
                }
                start = Clock::now();
                return true;
            };
            // Feed one ordered stream and retain at most three converted frames.
            hevc::decode(*stream, {1, 3}, consume, stream->restart(target));
        } catch (const std::exception &e) {
            std::lock_guard guard(mutex_);
            if (active == generation_ && !quit_) {
                error_ = e.what();
                PostMessageW(window_, ready, 0, 0);
            }
        }
    }
}
