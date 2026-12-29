#include "recording.h"
#include "live_decoder.h"
#include "raw_file.h"
#include <windows.h>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#include <share.h>
#include <sys/stat.h>
#include <stdexcept>

namespace video {
namespace {
class File {
    std::FILE *handle_ = nullptr;
public:
    ~File() { if (handle_) std::fclose(handle_); }
    File() = default;
    File(const File &) = delete;
    File &operator=(const File &) = delete;
    std::FILE *get() const { return handle_; }
    void flush() {
        if (handle_ && std::fflush(handle_)) throw std::runtime_error("Cannot flush recording");
    }
    void close() {
        auto *f = handle_;
        handle_ = nullptr;
        if (f && std::fclose(f)) throw std::runtime_error("Cannot finish recording");
    }
    void open(const std::filesystem::path &dir, const wchar_t *type, const wchar_t *extension) {
        close();
        std::filesystem::create_directories(dir);
        SYSTEMTIME now{};
        GetLocalTime(&now);
        wchar_t time[48];
        std::swprintf(time, std::size(time), L"%04d%02d%02d_%02d%02d%02d_%03d_",
                      now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, now.wMilliseconds);
        for (unsigned i = 0; i < 1000; ++i) {
            auto name = std::wstring(time) + type;
            if (i) name += L"_" + std::to_wstring(i);
            const auto path = dir / (name + extension);
            const int fd = _wsopen(path.c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY | _O_NOINHERIT,
                                   _SH_DENYWR, _S_IREAD | _S_IWRITE);
            if (fd < 0 && errno == EEXIST) continue;
            if (fd < 0) break;
            handle_ = _fdopen(fd, "wb");
            if (!handle_) { _close(fd); break; }
            std::setvbuf(handle_, nullptr, _IOFBF, 65536);
            return;
        }
        throw std::runtime_error("Cannot create recording");
    }
};

const wchar_t *extension(hevc::Codec codec) {
    switch (codec) {
        case hevc::Codec::AVC: return L".h264";
        case hevc::Codec::HEVC: return L".h265";
        case hevc::Codec::AV1: return L".obu";
    }
    throw std::runtime_error("Unknown codec");
}

struct Outputs {
    File raw, stream;
    net::Time start{};
    uint64_t connection = 0, next = 0;
    std::optional<hevc::Codec> codec;
    bool synced = false;

    void stopStream() {
        synced = false;
        codec.reset();
        stream.close();
    }
    void frame(const std::filesystem::path &directory, const net::Unit &unit) {
        if (unit.connection != connection) stopStream();
        if (unit.number != next) synced = false;
        std::optional<hevc::Sequence> first;
        try {
            first = independentSequence(unit, !synced);
        } catch (const std::runtime_error &) {
            // A damaged key cannot start a clip. Its original bytes are in the raw file.
            synced = false;
            return;
        }
        if (first) {
            if (codec != first->codec) {
                stream.open(directory, L"码流数据", extension(first->codec));
                codec = first->codec;
            }
            synced = true;
        }
        if (!synced) return;
        connection = unit.connection;
        next = uint64_t(unit.number) + 1;
        if (std::fwrite(unit.data.data(), 1, unit.data.size(), stream.get()) != unit.data.size())
            throw std::runtime_error("Cannot save elementary stream");
    }
};
} // namespace

Recorder::Recorder(std::filesystem::path directory, bool udp)
    : directory_(std::move(directory)), udp_(udp), worker_(&Recorder::run, this) {}

Recorder::~Recorder() {
    {
        std::lock_guard lock(mutex_);
        quitting_ = true;
    }
    ready_.notify_one();
    worker_.join();
}

SaveStatus Recorder::status() const {
    std::lock_guard lock(mutex_);
    return status_;
}

void Recorder::set(bool raw, bool stream) {
    std::lock_guard lock(mutex_);
    if (raw == status_.raw && stream == status_.stream) return;
    const unsigned enabled = (raw ? Raw : 0u) | (stream ? Stream : 0u);
    if (stream != status_.stream) status_.waitingForKey = stream;
    status_.raw = raw;
    status_.stream = stream;
    status_.error.clear();
    enabled_ = enabled;
    Job command;
    command.enabled = enabled;
    queue_.push_back(std::move(command));
    ready_.notify_one();
}

void Recorder::received(net::WireEvent event, const uint8_t *data, size_t size) {
    if (!(enabled_ & Raw)) return;
    Job job;
    job.mode = Raw;
    job.event = event;
    submit(std::move(job), data, size);
}

void Recorder::parsed(const net::Unit &unit) {
    if (!(enabled_ & Stream)) return;
    Job job;
    job.mode = Stream;
    job.unit.number = unit.number;
    job.unit.connection = unit.connection;
    job.unit.independent = unit.independent;
    submit(std::move(job), unit.data.data(), unit.data.size());
}

void Recorder::submit(Job job, const uint8_t *data, size_t size) {
    constexpr size_t limit = 32u << 20;
    std::lock_guard lock(mutex_);
    if (!(enabled_ & job.mode)) return;
    if (size > limit - bytes_ || queue_.size() >= 16384) {
        // Preserve the valid prefix. Never drop arbitrary pieces inside a file.
        enabled_ = 0;
        status_ = {false, false, false, L"写盘积压，已停止保存。请换用更快的磁盘"};
        queue_.emplace_back();
    } else {
        if (size) job.unit.data.assign(data, data + size);
        bytes_ += size;
        queue_.push_back(std::move(job));
    }
    ready_.notify_one();
}

void Recorder::run() {
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    Outputs files;
    auto flushAt = Time::max();
    for (;;) {
        Job job;
        bool flush = false;
        {
            std::unique_lock lock(mutex_);
            auto ready = [&] { return quitting_ || !queue_.empty(); };
            if (flushAt == Time::max()) ready_.wait(lock, ready);
            else ready_.wait_until(lock, flushAt, ready);
            if (queue_.empty() && quitting_) break;
            flush = Clock::now() >= flushAt;
            if (!flush) {
                job = std::move(queue_.front());
                bytes_ -= job.unit.data.size();
                queue_.pop_front();
            }
        }
        try {
            // Make even a stalled stream visible on disk, and surface deferred write errors.
            if (flush) {
                flushAt = Time::max();
                files.raw.flush();
                files.stream.flush();
                continue;
            }
            if (job.mode && flushAt == Time::max())
                flushAt = Clock::now() + std::chrono::milliseconds(500);
            if (!job.mode) {
                if (!(job.enabled & Raw)) files.raw.close();
                if (!(job.enabled & Stream)) files.stopStream();
            } else if (job.mode == Raw) {
                if (!files.raw.get()) {
                    files.raw.open(directory_, L"原始数据", L".vraw");
                    files.start = job.event.time;
                    net::raw::begin(files.raw.get(), udp_);
                }
                net::raw::append(files.raw.get(), job.event, files.start, job.unit.data);
            } else {
                files.frame(directory_, job.unit);
                std::lock_guard lock(mutex_);
                status_.waitingForKey = status_.stream && !files.synced;
            }
        } catch (const std::exception &) {
            try { files.raw.close(); } catch (...) {}
            try { files.stopStream(); } catch (...) {}
            std::lock_guard lock(mutex_);
            enabled_ = 0;
            queue_.clear();
            bytes_ = 0;
            status_ = {false, false, false, L"保存失败，请检查目录权限和磁盘空间"};
        }
    }
}
} // namespace video
