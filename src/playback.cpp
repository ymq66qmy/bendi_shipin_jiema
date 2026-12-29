#include "playback.h"
#include "live_decoder.h"

#include <chrono>
#include <stdexcept>

namespace {
using Clock = std::chrono::steady_clock;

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

} // namespace

Playback::Playback(HWND window, const ImageOutput &output) : window_(window), output_(output), worker_(&Playback::run, this) {}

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
    observer_.reset();
    target_ = target;
    backend_ = backend;
    measure_ = measure;
    reopen_ = reopen_ || reopen;
    resetRequest();
}

void Playback::listen(const net::Endpoint &local, hevc::Backend backend, net::ProtocolFactory protocol,
                      std::shared_ptr<net::CaptureObserver> observer) {
    startInput(local, backend, std::move(protocol), std::move(observer));
}

void Playback::replay(const std::filesystem::path &path, hevc::Backend backend, net::ProtocolFactory protocol) {
    startInput(path, backend, std::move(protocol), {});
}

void Playback::startInput(net::Input input, hevc::Backend backend, net::ProtocolFactory protocol,
                          std::shared_ptr<net::CaptureObserver> observer) {
    std::lock_guard lock(mutex_);
    path_.clear();
    local_ = std::move(input);
    protocol_ = std::move(protocol);
    observer_ = std::move(observer);
    backend_ = backend;
    target_ = 0;
    measure_ = false;
    resetRequest();
    live_.replay = std::holds_alternative<std::filesystem::path>(*local_);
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
        const auto observer = observer_;
        const auto protocol = protocol_;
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
            if (stream && ((backend == hevc::Backend::HiSi && stream->sequence().codec != hevc::Codec::HEVC) ||
                           (backend.gpu() && stream->sequence().filmGrain)))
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
                    output_.convert(picture.frame, *frame);
                    frame->index = picture.number;
                    frame->codec = sequence.codec;
                    frame->filmGrain = sequence.filmGrain;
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
                }, protocol, observer.get());
                using video::LiveEvent;
                video::LiveDecoder decoder(backend, consume, [&](LiveEvent event, const char *error) {
                    if (event == LiveEvent::Started) {
                        sequence = decoder.sequence();
                        backend = decoder.backend();
                        label = versionLabel(backend);
                    }
                    std::lock_guard guard(mutex_);
                    if (cancelled() || connection != live_.input.connections) return;
                    live_.waitingForKey = event != LiveEvent::Started;
                    switch (event) {
                    case LiveEvent::Started: live_.lastError.clear(); break;
                    case LiveEvent::Skipped: ++live_.skipped; break;
                    case LiveEvent::Damaged:
                        ++live_.decodeErrors;
                        live_.lastError = error;
                        break;
                    case LiveEvent::Ended:
                        live_.ended = true;
                        PostMessageW(window_, ready, 0, 0);
                        break;
                    }
                }, [&] { start = Clock::now(); });
                video::EncodedFrame unit;
                while (receiver.read(unit, cancelled)) {
                    if (connection != unit.connection) {
                        connection = unit.connection;
                        lastPreview = {};
                    }
                    if (cancelled() || !decoder.submit(unit)) break;
                }
                if (!cancelled() && std::holds_alternative<std::filesystem::path>(*local)) {
                    std::lock_guard guard(mutex_);
                    if (!cancelled()) {
                        live_.finished = true;
                        PostMessageW(window_, ready, 0, 0);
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
