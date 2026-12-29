#include "playback.h"
#include "channel.h"

#include <chrono>
#include <stdexcept>

#include <cmath>
#include <cstring>
#include <emmintrin.h>

namespace {
using Clock = std::chrono::steady_clock;

// Planar HiSi 4:2:0 to Windows BGRA. The SDK reports strides in samples,
// including for Main 10 where each sample occupies two bytes.
struct Matrix {
    __m128i y, bu, gu, gv, rv, offset;
    explicit Matrix(const hevc::Frame &f) {
        const bool hd = f.matrix == 1 || (f.matrix == 2 && f.height >= 720);
        const double kr = f.matrix == 9 ? .2627 : hd ? .2126 : .299;
        const double kb = f.matrix == 9 ? .0593 : hd ? .0722 : .114;
        const double kg = 1 - kr - kb;
        const double chroma = f.fullRange ? 1 : 255.0 / 224;
        auto coeff = [](double x) { return _mm_set1_epi16(short(std::lround(x * 8192))); };
        y = coeff(f.fullRange ? 1 : 255.0 / 219);
        bu = coeff(2 * (1 - kb) * chroma);
        gu = coeff(-2 * kb * (1 - kb) / kg * chroma);
        gv = coeff(-2 * kr * (1 - kr) / kg * chroma);
        rv = coeff(2 * (1 - kr) * chroma);
        offset = _mm_set1_epi16(f.fullRange ? 0 : 16 << 6);
    }
};

template<class T>
__m128i samples(const T *p, bool chroma) {
    __m128i v;
    if constexpr (sizeof(T) == 1) {
        if (chroma) {
            int four;
            std::memcpy(&four, p, 4);
            v = _mm_cvtsi32_si128(four);
        } else v = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(p));
        v = _mm_slli_epi16(_mm_unpacklo_epi8(v, _mm_setzero_si128()), 6);
    } else {
        v = chroma ? _mm_loadl_epi64(reinterpret_cast<const __m128i *>(p))
                   : _mm_loadu_si128(reinterpret_cast<const __m128i *>(p));
        v = _mm_slli_epi16(v, 4);
    }
    return chroma ? _mm_sub_epi16(_mm_unpacklo_epi16(v, v), _mm_set1_epi16(128 << 6)) : v;
}

template<class T>
void convert(const hevc::Frame &f, unsigned char *pixels) {
    const Matrix m(f);
    for (unsigned i = 0; i < f.height; ++i) {
        const auto *y = reinterpret_cast<const T *>(f.planes[0]) + i * f.stride[0];
        const auto *u = reinterpret_cast<const T *>(f.planes[1]) + (i / 2) * f.stride[1];
        const auto *v = reinterpret_cast<const T *>(f.planes[2]) + (i / 2) * f.stride[2];
        auto *row = pixels + size_t(i) * f.width * 4;
        for (unsigned j = 0; j < f.width; j += 8) {
            // Recompute the last full block at the right edge for cropped widths.
            const unsigned x = std::min(j, f.width - 8);
            const auto cb = samples(u + x / 2, true);
            const auto cr = samples(v + x / 2, true);
            const auto luma = _mm_sub_epi16(samples(y + x, false), m.offset);
            const auto base = _mm_add_epi16(_mm_mulhi_epi16(luma, m.y), _mm_set1_epi16(4));
            const auto channel = [&](const __m128i c) {
                auto scaled = _mm_srai_epi16(_mm_add_epi16(base, c), 3);
                return _mm_packus_epi16(scaled, scaled);
            };
            auto blue = channel(_mm_mulhi_epi16(cb, m.bu));
            auto red = channel(_mm_mulhi_epi16(cr, m.rv));
            auto green = channel(_mm_add_epi16(_mm_mulhi_epi16(cb, m.gu), _mm_mulhi_epi16(cr, m.gv)));
            auto bg = _mm_unpacklo_epi8(blue, green);
            auto ra = _mm_unpacklo_epi8(red, _mm_set1_epi8(-1));
            auto *dst = reinterpret_cast<__m128i *>(row + x * 4);
            _mm_storeu_si128(dst, _mm_unpacklo_epi16(bg, ra));
            _mm_storeu_si128(dst + 1, _mm_unpackhi_epi16(bg, ra));
        }
    }
}

void render(const hevc::Frame &in, Surface &out) {
    if (in.width < 8 || in.width % 2) throw std::runtime_error("Invalid YUV 4:2:0 width");
    const size_t size = size_t(in.width) * in.height * 4;
    if (out.capacity < size) {
        out.pixels.reset(new unsigned char[size]);
        out.capacity = size;
    }
    if (in.depth == 8) convert<uint8_t>(in, out.pixels.get());
    else convert<uint16_t>(in, out.pixels.get());
    out.width = in.width;
    out.height = in.height;
    out.depth = in.depth;
    out.format = in.depth == 8 ? L"yuv420p" : L"yuv420p10le";
}

// Use the CLI's automatic parallelism on the indexed stream. Count completed
// pictures only, including those from additional passes on short clips.
size_t measureSecond(const hevc::Stream &stream, hevc::Backend backend,
                     const std::atomic_ullong &generation, unsigned long long active, size_t &gpuFrames) {
    std::atomic_size_t cpu{0}, gpu{0};
    const auto end = Clock::now() + std::chrono::seconds(1);
    auto count = [&](const hevc::Picture &picture) {
        if (generation.load(std::memory_order_relaxed) != active || Clock::now() >= end)
            return false;
        (picture.adapter < 0 ? cpu : gpu).fetch_add(1, std::memory_order_relaxed);
        return true;
    };
    while (generation == active && Clock::now() < end)
        hevc::decode(stream, {0, 0, backend, false, end}, count);
    gpuFrames = gpu.load();
    return cpu.load() + gpuFrames;
}

std::wstring versionLabel(hevc::Backend backend) {
    const auto version = hevc::backendVersion(backend);
    const auto pos = version.find_first_of("0123456789", version.rfind("H265Dec ", 0) == 0 ? 8 : 0);
    const auto number = pos == std::string::npos ? version :
        version.substr(pos, version.find_first_not_of("0123456789.", pos) - pos);
    return {number.begin(), number.end()};
}

unsigned playbackThreads(hevc::Backend backend) {
    return backend == hevc::Backend::HiSi ? 2 : backend == hevc::Backend::FFmpeg ? 3 : 1;
}

// A missing key flag is recoverable when the payload itself contains
// parameter sets. Stream::repeatable verifies the actual IDR below.
bool parameterSets(const std::vector<uint8_t> &data) {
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
           a.matrix == b.matrix && a.fullRange == b.fullRange;
}
} // namespace

Playback::Playback(HWND window) : window_(window), worker_(&Playback::run, this) {}

Playback::~Playback() {
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
        ++generation_;
    }
    changed_.notify_one();
    worker_.join();
}

void Playback::request(const std::filesystem::path &path, size_t target, bool reopen,
                       hevc::Backend backend, bool measure) {
    std::lock_guard lock(mutex_);
    path_ = path;
    local_.reset();
    target_ = target;
    backend_ = backend;
    measure_ = measure;
    reopen_ = reopen_ || reopen;
    resetRequest();
}

void Playback::listen(const net::Endpoint &local, hevc::Backend backend) {
    std::lock_guard lock(mutex_);
    path_.clear();
    local_ = local;
    backend_ = backend;
    target_ = 0;
    measure_ = false;
    resetRequest();
}

void Playback::stop() { request({}, 0); }

LiveStatus Playback::liveStatus() {
    std::lock_guard lock(mutex_);
    return live_;
}

void Playback::resetRequest() {
    ++generation_;
    live_ = {};
    error_.clear();
    retryOnCpu_ = false;
    rate_ = DecodeRate{};
    while (!pending_.empty()) {
        spare_.push_back(std::move(pending_.front()));
        pending_.pop_front();
    }
    changed_.notify_one();
}

DecodeSample Playback::lastSecond() {
    std::lock_guard lock(mutex_);
    return rate_.lastSecond(Clock::now());
}

void Playback::resetRate() {
    std::lock_guard lock(mutex_);
    rate_ = DecodeRate{};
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

std::string Playback::error(bool *retryOnCpu) {
    std::lock_guard lock(mutex_);
    if (retryOnCpu) *retryOnCpu = retryOnCpu_;
    return error_;
}

void Playback::run() {
    unsigned long long active = 0;
    std::unique_ptr<hevc::Stream> stream;
    std::filesystem::path loaded;
    std::optional<size_t> measuredFps;
    size_t gpuFrames = 0;
    hevc::Backend lastBackend = hevc::Backend::HiSi;
    for (;;) {
        std::unique_lock lock(mutex_);
        changed_.wait(lock, [&] { return quit_ || generation_ != active; });
        if (quit_) return;
        active = generation_;
        const auto path = path_;
        const auto local = local_;
        const auto target = target_;
        auto backend = backend_;
        const bool measure = measure_;
        const bool reload = reopen_;
        reopen_ = false;
        lock.unlock();
        try {
            if (path.empty()) {
                stream.reset();
                measuredFps.reset();
                if (!local) continue;
            } else if (reload || !stream || path != loaded) {
                measuredFps.reset();
                stream.reset();
                stream = std::make_unique<hevc::Stream>(path);
                loaded = path;
            }
            if (stream && backend == hevc::Backend::HiSi && stream->sequence().codec == hevc::Codec::AVC)
                backend = hevc::Backend::FFmpeg;
            if (lastBackend != backend) measuredFps.reset();
            lastBackend = backend;
            if (measure) {
                try {
                    measuredFps = measureSecond(*stream, backend, generation_, active, gpuFrames);
                } catch (const std::exception &) {
                    // A parallel benchmark failure need not prevent ordered playback.
                    measuredFps.reset();
                }
                std::lock_guard guard(mutex_);
                if (quit_ || generation_ != active) {
                    measuredFps.reset();
                    continue;
                }
                rate_ = DecodeRate{};
            }
            auto label = stream ? versionLabel(backend) : std::wstring{};
            auto sequence = stream ? stream->sequence() : hevc::Sequence{};
            uint64_t connection = 0;
            DecodeSample cumulative;
            auto start = Clock::now();
            auto lastPreview = Clock::time_point{};
            auto cancelled = [&] { return active != generation_; };
            const hevc::Sink consume = [&](const hevc::Picture &picture) {
                const auto work = Clock::now() - start;
                std::unique_lock guard(mutex_);
                if (cancelled()) return false;
                if (local && connection != live_.input.connections) return true;
                cumulative.add(work);
                rate_.record(Clock::now(), work);
                if (local) {
                    ++live_.decoded;
                    // Preserve all references and decode in order under load.
                    // Save the BGRA conversion first, before sacrificing GOPs.
                    const auto queued = live_.input.queued;
                    const auto spacing = std::chrono::milliseconds(queued >= 16 ? 66 : 33);
                    const auto now = Clock::now();
                    if (queued >= 8 && now - lastPreview < spacing) {
                        ++live_.previewSkipped;
                        start = now;
                        return true;
                    }
                    lastPreview = now;
                }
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
                    render(picture.frame, *frame);
                    frame->index = picture.number;
                    frame->codec = sequence.codec;
                    frame->backend = backend;
                    frame->version = label;
                    frame->total = stream ? stream->size() : 0;
                    frame->groups = stream ? stream->groups(hevc::Backend::FFmpeg).size() : 1;
                    frame->bytes = stream ? stream->bytes() : 0;
                    frame->fps = picture.fps;
                    frame->cumulative = cumulative;
                    frame->measuredFps = measuredFps;
                    frame->measuredGpuFrames = measuredFps ? gpuFrames : 0;
                    guard.lock();
                    if (cancelled()) return false;
                    // Keep the previous preview available until its replacement
                    // is ready. A slow UI never blocks the live decoder.
                    if (local) {
                        if (connection != live_.input.connections) return true;
                        if (!pending_.empty()) {
                            pending_.back().swap(frame);
                            spare_.push_back(std::move(frame));
                            start = Clock::now();
                            return true;
                        }
                    }
                    pending_.push_back(std::move(frame));
                    if (pending_.size() == 1) PostMessageW(window_, ready, 0, 0);
                }
                start = Clock::now();
                return true;
            };
            if (local) {
                const auto preferred = backend;
                net::Receiver receiver(*local, [&](const net::Status &status) {
                    std::lock_guard guard(mutex_);
                    if (cancelled()) return;
                    if (status.connections != live_.input.connections) {
                        live_.ended = false;
                        live_.waitingForKey = true;
                        live_.lastError.clear();
                        rate_ = DecodeRate{};
                        // Keep the displayed surface, never publish a queued
                        // or in-flight preview from the previous connection.
                        if (!pending_.empty()) {
                            spare_.push_back(std::move(pending_.front()));
                            pending_.pop_front();
                        }
                    }
                    live_.input = status;
                });
                std::unique_ptr<hevc::Channel> decoder;
                net::Unit unit;
                size_t expected = 0;
                auto damaged = [&](const std::runtime_error &error) {
                    decoder.reset();
                    std::lock_guard guard(mutex_);
                    if (cancelled() || connection != live_.input.connections) return;
                    ++live_.decodeErrors;
                    live_.lastError = error.what();
                    live_.waitingForKey = true;
                };
                auto drain = [&] {
                    if (!decoder) return;
                    start = Clock::now();
                    try { decoder->drain(); }
                    catch (const std::runtime_error &e) { damaged(e); }
                    decoder.reset();
                };
                while (receiver.read(unit, cancelled)) {
                    if (connection != unit.connection) {
                        decoder.reset();
                        connection = unit.connection;
                        lastPreview = {};
                    }
                    if (unit.data.empty()) {
                        // A boundary ends one stream, never the listener.
                        drain();
                        std::lock_guard guard(mutex_);
                        if (!cancelled() && connection == live_.input.connections) {
                            live_.ended = true;
                            live_.waitingForKey = true;
                            PostMessageW(window_, ready, 0, 0);
                        }
                        continue;
                    }
                    if (decoder && unit.number != expected) drain();
                    if (cancelled()) break;
                    try {
                        if (unit.independent || (!decoder && parameterSets(unit.data))) {
                            hevc::Stream first(unit.data.data(), unit.data.size());
                            if (first.size() != 1 || !first.repeatable())
                                throw std::runtime_error("Expected one IDR with parameter sets");
                            if (decoder && !sameFormat(sequence, first.sequence())) drain();
                            if (!decoder) {
                                sequence = first.sequence();
                                backend = preferred;
                                if (backend.combined() || !backend.supports(sequence.depth, sequence.codec))
                                    backend = hevc::Backend::FFmpeg;
                                label = versionLabel(backend);
                                decoder = hevc::makeChannel(sequence, {1, playbackThreads(backend), backend}, consume);
                                std::lock_guard guard(mutex_);
                                if (cancelled()) break;
                                if (connection != live_.input.connections) continue;
                                live_.waitingForKey = false;
                                live_.lastError.clear();
                            }
                        }
                        if (!decoder) {
                            std::lock_guard guard(mutex_);
                            if (cancelled()) break;
                            if (connection == live_.input.connections) {
                                ++live_.skipped;
                                live_.waitingForKey = true;
                            }
                            continue;
                        }
                        expected = size_t(unit.number) + 1;
                        start = Clock::now();
                        if (!decoder->push(unit.data.data(), unit.data.size(), unit.number)) break;
                        // Prevent a bad stream that produces no pictures from
                        // accumulating unbounded pending frame numbers.
                        if (decoder->pending() > 64) throw std::runtime_error("No decoder output");
                    } catch (const std::runtime_error &e) {
                        damaged(e);
                    }
                }
                continue;
            }
            // Feed one ordered stream and retain at most three converted frames.
            hevc::decode(*stream, {1, playbackThreads(backend), backend, backend.combined()}, consume,
                         stream->restart(target, backend));
        } catch (const std::exception &e) {
            std::lock_guard guard(mutex_);
            if (active == generation_ && !quit_) {
                error_ = e.what();
                // A failed file read or index is independent of the decoder.
                retryOnCpu_ = backend.gpu() && stream && loaded == path;
                PostMessageW(window_, ready, 0, 0);
            }
        }
    }
}
