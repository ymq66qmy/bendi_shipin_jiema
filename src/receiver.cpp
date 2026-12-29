#include "network.h"
#include "raw_file.h"
#include <algorithm>

namespace net {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

Receiver::Receiver(Input input, Progress progress, ProtocolFactory factory, CaptureObserver *observer)
    : progress_(std::move(progress)), observer_(observer),
      worker_([this, input = std::move(input), factory = std::move(factory)] {
        std::exception_ptr error;
        try {
            if (const auto *local = std::get_if<Endpoint>(&input))
                capture(*local, stop_, factory, *this, observer_);
            else {
                raw::replay(std::get<std::filesystem::path>(input), stop_, factory, *this);
                if (!stop_ && status_.connected) finish(true);
            }
        }
        catch (...) { error = std::current_exception(); }
        std::lock_guard lock(mutex_);
        error_ = error;
        done_ = true;
        changed_.notify_one();
    }) {}

Receiver::~Receiver() {
    stop_ = true;
    changed_.notify_one();
    worker_.join();
}

void Receiver::publish() {
    status_.queued = queue_.size();
    status_.queuedBytes = queue_.bytes();
    status_.waitingAfterDrop = queue_.waitingAfterDrop();
    if (progress_) progress_(status_);
}

void Receiver::begin() {
    std::lock_guard lock(mutex_);
    // A new session supersedes any backlog and pending end marker.
    status_.dropped += queue_.clear();
    ++status_.connections;
    status_.connected = true;
    status_.rebinding = false;
    status_.interrupted = status_.stalled = boundary_ = false;
    publish();
    changed_.notify_one();
}

void Receiver::finish(bool interrupted) {
    std::lock_guard lock(mutex_);
    if (interrupted) ++status_.interruptions;
    status_.interrupted = interrupted;
    status_.connected = status_.stalled = false;
    boundary_ = true;
    publish();
    changed_.notify_one();
}

void Receiver::enqueue(Unit unit) {
    if (stop_) return;
    unit.connection = status_.connections;
    // Only the capture worker modifies the connection number. The recording
    // sees every parsed frame, even if playback later sheds a backlog.
    if (observer_) observer_->parsed(unit);
    std::lock_guard lock(mutex_);
    status_.bytes += unit.data.size();
    ++status_.frames;
    status_.stalled = false;
    status_.dropped += queue_.push(std::move(unit), Clock::now());
    publish();
    changed_.notify_one();
}

bool Receiver::read(Unit &unit, const std::function<bool()> &cancelled) {
    std::unique_lock lock(mutex_);
    while (!cancelled()) {
        const auto now = Clock::now();
        if (queue_.size() && queue_.readyAt(now) <= now) {
            unit = queue_.pop(now);
            publish();
            return true;
        }
        if (boundary_ && !queue_.size()) {
            boundary_ = false;
            unit = {};
            unit.connection = status_.connections;
            return true;
        }
        if (done_ && !queue_.size()) break;
        changed_.wait_until(lock, std::min(now + 50ms, queue_.readyAt(now)));
    }
    if (!cancelled() && error_) std::rethrow_exception(error_);
    return false;
}

void Receiver::stalled() {
    std::lock_guard lock(mutex_);
    if (!status_.stalled) { status_.stalled = true; publish(); }
}

void Receiver::loss(size_t lost, size_t invalid) {
    std::lock_guard lock(mutex_);
    status_.lost += lost;
    status_.invalid += invalid;
    publish();
}

void Receiver::listening(uint16_t port) {
    std::lock_guard lock(mutex_);
    status_.port = port;
    status_.rebinding = false;
    publish();
}

void Receiver::rebinding() {
    if (status_.connected) finish(true);
    std::lock_guard lock(mutex_);
    status_.rebinding = true;
    publish();
}
} // namespace net
