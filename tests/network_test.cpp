#include <winsock2.h>
#include "playback.h"
#include "sender.h"
#include "protocol.h"
#include <cstdio>
#include <cstring>
#include <future>
#include <mutex>
#include <stdexcept>

namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

void require(bool ok, const char *message) {
    if (!ok) throw std::runtime_error(message);
}

void protocol() {
    using namespace net;
    std::vector<Unit> frames;
    Reassembler receiver([&](Unit unit) { frames.push_back(std::move(unit)); });
    std::vector<uint8_t> input(fragmentSize + 7, 55);
    input.back() = 97;
    auto accept = [&](const auto &packet) { return receiver.accept(packet.data(), packet.size()); };
    auto fragment = [&](uint32_t number, uint32_t offset) {
        return record({number, uint32_t(input.size()), offset, Independent}, input.data(), true);
    };
    auto bad = fragment(0, 0);
    bad.front() = 0;
    require(!accept(bad), "Bad magic accepted");
    bad = fragment(0, 0);
    bad[8] = 255;
    require(!accept(bad), "Oversize frame accepted");
    bad = fragment(0, 0);
    bad[15] = 1;
    require(!accept(bad), "Bad fragment offset accepted");
    bad = fragment(0, 0);
    bad.back() = 0;
    require(!accept(bad), "Bad tail accepted");
    require(!receiver.accept(bad.data(), 3), "Short packet accepted");
    accept(fragment(1, 0));
    accept(fragment(1, fragmentSize));
    accept(fragment(0, fragmentSize));
    accept(fragment(0, fragmentSize));
    require(frames.empty(), "Released a partial/early frame");
    accept(fragment(0, 0));
    require(frames.size() == 2 && frames[0].data == input && frames[1].number == 1, "Reorder failed");
    accept(fragment(2, 0));
    accept(fragment(3, 0));
    accept(record({4, 0, 0, End}, nullptr, true));
    accept(fragment(3, fragmentSize));
    receiver.finish();
    require(receiver.complete() && receiver.lost == 1 && frames.size() == 3 &&
            frames.back().number == 3 && frames.back().data == input, "Incorrect loss handling");
    require(checksum(reinterpret_cast<const uint8_t *>("123456789"), 9) == 0xcbf43926,
            "Invalid CRC-32");
    Reassembler delayed([&](Unit unit) { frames.push_back(std::move(unit)); });
    const auto now = Clock::now();
    auto broken = record({80, 7, 0, Independent, 9, 33333, checksum(input.data(), 7)}, input.data(), true);
    broken[extendedSize] ^= 1;
    delayed.accept(broken.data(), broken.size(), now);
    require(delayed.corrupt == 1 && frames.size() == 3, "Bad UDP checksum accepted");
    auto next = record({81, 7, 0, Independent, 9, 33333, checksum(input.data(), 7)}, input.data(), true);
    delayed.accept(next.data(), next.size(), now + 5ms);
    delayed.expire(now + 100ms);
    require(frames.size() == 3, "Reorder deadline too early");
    delayed.expire(now + 151ms);
    require(delayed.lost == 1 && frames.size() == 4 && frames.back().number == 81, "Hole not retired");
}

void buffering() {
    using namespace net;
    FrameBuffer ring;
    const auto t = Clock::now();
    auto unit = [](uint32_t n) { return Unit{n, n % 20 == 0, {1}, 20000}; };
    ring.push(unit(0), t);
    require(ring.readyAt(t) == t + 60ms, "No initial jitter buffer");
    ring.push(unit(1), t + 1ms);
    require(ring.pop(t + 60ms).number == 0 && ring.readyAt(t + 60ms) == t + 80ms,
            "Burst not paced at sender rate");
    ring.pop(t + 80ms);
    ring.push(unit(2), t + 2s);
    require(ring.readyAt(t + 2s) == t + 2060ms, "Did not rebuffer after starvation");
    ring.clear();
    for (uint32_t i = 0; i < 240; ++i) {
        ring.push(unit(i), t);
        require(ring.pop(t).number == i && !ring.bytes(), "Ring wrap or byte accounting failed");
    }
    for (uint32_t i = 1; i <= 60; ++i) ring.push(unit(i), t);
    require(ring.push(unit(61), t) == 59 && ring.size() == 2 &&
            ring.pop(t).number == 60, "Overflow did not retain newest IDR");
    ring.clear();
    for (uint32_t i = 0; i < 4; ++i) ring.push({i, i == 0, std::vector<uint8_t>(maxFrame)}, t);
    require(ring.bytes() == (32u << 20) && ring.push(unit(5), t) == 5 && ring.size() == 0,
            "Byte limit failed");
    require(ring.push(unit(6), t) == 1 && !ring.push(unit(20), t) && ring.pop(t).number == 20,
            "Did not wait for safe restart after overload");
    ring.push(unit(0), t);
    require(ring.push(unit(20), t + 600ms) == 1 && ring.pop(t + 600ms).number == 20,
            "Failed to catch up after decoder stall");
}

template<class Predicate>
void waitFor(Playback &player, Predicate ready, int seconds = 10) {
    const auto deadline = Clock::now() + std::chrono::seconds(seconds);
    while (!ready()) {
        const auto error = player.error();
        if (!error.empty()) throw std::runtime_error(error);
        require(Clock::now() < deadline, "Timed out waiting for playback");
        std::this_thread::sleep_for(1ms);
    }
}

net::Endpoint start(Playback &player, bool udp) {
    net::Endpoint endpoint{udp, L"127.0.0.1", 0};
    player.listen(endpoint);
    waitFor(player, [&] { return player.liveStatus().input.port; });
    endpoint.port = player.liveStatus().input.port;
    return endpoint;
}

struct TestPeer {
    SOCKET socket;
    explicit TestPeer(net::Endpoint ep) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(ep.port);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socket = ::socket(AF_INET, ep.udp ? SOCK_DGRAM : SOCK_STREAM, 0);
        require(socket != INVALID_SOCKET &&
                !connect(socket, reinterpret_cast<sockaddr *>(&a), sizeof a), "Cannot connect test socket");
    }
    ~TestPeer() { closesocket(socket); }
    void write(const std::vector<uint8_t> &bytes) const {
        const int n = send(socket, reinterpret_cast<const char *>(bytes.data()), int(bytes.size()), 0);
        require(n == int(bytes.size()), "Test socket write failed");
    }
};

void faults(Playback &player, const hevc::Stream &input) {
    WSADATA data{};
    require(WSAStartup(MAKEWORD(2, 2), &data) == 0, "WSAStartup failed");
    {
        const auto local = start(player, false);
        TestPeer stalled(local);
        stalled.write({'H', 'V'});
        waitFor(player, [&] { return player.liveStatus().input.connected; });
        // A replacement connection must interrupt a blocked partial read.
        TestPeer malformed(local);
        auto bad = net::record({0, 1, 0, 0}, input.data(0), false);
        bad.back() = 0;
        malformed.write({bad.begin(), bad.begin() + 7});
        std::this_thread::sleep_for(20ms);
        malformed.write({bad.begin() + 7, bad.end()});
        waitFor(player, [&] { return player.liveStatus().input.invalid == 1; });
        require(player.liveStatus().input.connections == 2, "TCP takeover failed");
        const auto key = net::record({43, uint32_t(input.length(0)), 0, net::Independent}, input.data(0), false);
        malformed.write(key);
        malformed.write(net::record({44, 0, 0, net::End}, nullptr, false));
        waitFor(player, [&] { return player.liveStatus().ended; });
        require(player.liveStatus().decoded == 1, "Did not recover after a bad TCP tail");
        // Disconnect during header, payload, and trailer without reopening the listener.
        for (size_t cut : {size_t(5), key.size() / 2, key.size() - 1}) {
            const auto before = player.liveStatus().input.interruptions;
            {
                TestPeer partial(local);
                partial.write({key.begin(), key.begin() + cut});
            }
            waitFor(player, [&] { return player.liveStatus().input.interruptions == before + 1; });
        }
        TestPeer resumed(local);
        resumed.write(net::record({41, 1, 0, 0}, input.data(0), false));
        resumed.write(net::record({42, 1, 0, net::Independent}, input.data(0), false));
        waitFor(player, [&] { return player.liveStatus().input.stalled; });
        require(player.liveStatus().waitingForKey && player.liveStatus().decodeErrors == 1,
                "Bad IDR did not trigger recovery");
        resumed.write(key);
        resumed.write(net::record({44, 0, 0, net::End}, nullptr, false));
        waitFor(player, [&] { return player.liveStatus().ended && player.liveStatus().decoded == 2; });
        require(player.liveStatus().skipped == 1 && player.liveStatus().input.connections == 6,
                "TCP mid-GOP reconnect did not resume from a fresh IDR");
    }
    {
        const auto local = start(player, true);
        TestPeer udp(local);
        const auto bytes = uint32_t(input.length(0)), crc = net::checksum(input.data(0), bytes);
        auto key = [&](uint32_t session, uint32_t n, bool partial) {
            for (uint32_t offset = 0; offset < bytes; offset += net::fragmentSize) {
                udp.write(net::record({n, bytes, offset, net::Independent, session, 16667, crc}, input.data(0), true));
                if (partial) break;
            }
        };
        key(10, 100, true);
        key(11, 0, false);
        key(10, 100, false); // delayed packets must not replace session 11
        udp.write(net::record({1, 0, 0, net::End, 11}, nullptr, true));
        waitFor(player, [&] { return player.liveStatus().ended && player.liveStatus().input.connections == 2; });
        require(player.liveStatus().decoded == 1, "Stale UDP session decoded");
        key(12, 90, true); // no end record
        waitFor(player, [&] { return player.liveStatus().input.stalled; });
        waitFor(player, [&] { return player.liveStatus().input.interrupted; });
        net::sendStream(local, input, 25, 12);
        waitFor(player, [&] { return player.liveStatus().ended && player.liveStatus().decoded == 13; });
        require(player.liveStatus().input.connections == 4, "UDP timeout/reconnect failed");
    }
    {
        TestPeer udp(start(player, true));
        udp.write({'b','a','d'});
        // Lose frame 1. Frame 2 must never reach a decoder, then resume at
        // a self-contained IDR, with the final fragments arriving out of order.
        for (uint32_t n : {0u, 2u, 3u}) {
            const bool key = n != 2;
            const auto bytes = key ? uint32_t(input.length(0)) : 1u;
            for (size_t i = (bytes - 1) / net::fragmentSize + 1; i > 0; --i) {
                const auto offset = uint32_t((i - 1) * net::fragmentSize);
                udp.write(net::record({n, bytes, offset, key ? net::Independent : 0u}, input.data(0), true));
            }
        }
        udp.write(net::record({4, 0, 0, net::End}, nullptr, true));
        waitFor(player, [&] { return player.liveStatus().ended; });
        const auto status = player.liveStatus();
        std::unique_ptr<Surface> frame;
        require(status.input.invalid == 1 && status.input.lost == 1 && status.input.frames == 3 &&
                status.decoded == 2 && status.skipped == 1 && player.take(frame) && frame->index == 3,
                "Failed to recover from UDP loss at next IDR");
    }
    WSACleanup();
}

// Stop consuming entirely while the real sender fills the socket queue.
// Recovery must retain a decodable, byte-exact suffix, not arbitrary P frames.
void overload(const hevc::Stream &input, bool udp) {
    std::mutex mutex;
    std::condition_variable changed;
    net::Status status;
    size_t peak = 0;
    net::Endpoint endpoint{udp, L"127.0.0.1", 0};
    net::Receiver receiver(endpoint, [&](const net::Status &s) {
        std::lock_guard lock(mutex);
        status = s;
        peak = std::max(peak, s.queued);
        changed.notify_one();
    });
    {
        std::unique_lock lock(mutex);
        require(changed.wait_for(lock, 3s, [&] { return status.port; }), "No overload listener");
        endpoint.port = status.port;
    }
    constexpr size_t count = 132;
    net::sendStream(endpoint, input, 200, count);
    size_t dropped;
    {
        std::unique_lock lock(mutex);
        require(changed.wait_for(lock, 3s, [&] { return status.connections && !status.connected; }),
                "Overload did not finish");
        require(peak <= 60 && status.queuedBytes <= (32u << 20) && status.dropped > 0 &&
                status.queued + status.dropped == count, "Backlog not bounded");
        dropped = status.dropped;
        std::printf("%s burst frames=%zu peak=%zu dropped=%zu queued=%zu\n",
                    udp ? "UDP" : "TCP", count, peak, dropped, status.queued);
    }
    net::Unit unit;
    size_t n = dropped;
    const auto deadline = Clock::now() + 3s;
    while (receiver.read(unit, [&] { return Clock::now() > deadline; }) && !unit.data.empty()) {
        require((n != dropped || unit.independent) && n < count && unit.number == n &&
                unit.data.size() == input.length(n) && !std::memcmp(unit.data.data(), input.data(n), input.length(n)),
                "Invalid frame after catch-up");
        ++n;
    }
    require(n == count && dropped < count, "Newest frame not delivered");
}

void reconnectSender(Playback &player, const hevc::Stream &input) {
    const auto local = start(player, false);
    auto sender = std::async(std::launch::async, [&] { net::sendStream(local, input, 60, 90, false, 3); });
    waitFor(player, [&] { return player.liveStatus().input.frames >= 30; });
    {
        TestPeer interruption(local);
        interruption.write({'H'});
        waitFor(player, [&] { return player.liveStatus().input.connections >= 2; });
    }
    sender.get();
    waitFor(player, [&] {
        const auto status = player.liveStatus();
        return status.ended && status.input.connections >= 3;
    });
    std::unique_ptr<Surface> frame;
    require(player.take(frame) && frame->index == 89 && !player.liveStatus().decodeErrors,
            "TCP sender did not restart from an IDR");
    // A normally completed session must not close the listener. Exercise
    // the original HVS1 sender and slow input on the very same port.
    const auto before = player.liveStatus().decoded;
    net::sendStream(local, input, 8, 12, true);
    waitFor(player, [&] { return player.liveStatus().ended && player.liveStatus().decoded == before + 12; });
    require(player.take(frame) && frame->index == 11, "Old frame survived a new stream");
}

// Unlike the lossless loopback test, deliberately exceed real-time speeds.
// The latest picture must survive even when some queued GOPs are shed.
void fastSource(Playback &player, const hevc::Stream &input, bool udp) {
    constexpr size_t count = 300;
    const auto endpoint = start(player, udp);
    net::sendStream(endpoint, input, 240, count);
    waitFor(player, [&] { return player.liveStatus().ended; });
    const auto s = player.liveStatus();
    std::unique_ptr<Surface> frame;
    require(player.take(frame), "No preview after overload");
    std::printf("%s 240fps received=%zu decoded=%zu dropped=%zu preview_skipped=%zu last_index=%zu\n",
                udp ? "UDP" : "TCP", s.input.frames, s.decoded, s.input.dropped, s.previewSkipped, frame->index);
    require(s.input.frames == count && !s.input.lost && !s.input.invalid && !s.decodeErrors &&
            s.decoded + s.input.dropped == count && frame->index == count - 1 && !s.input.queued,
            "Failed to catch up to last picture");
}

void loopback(Playback &player, const hevc::Stream &input, const Surface *reference,
              bool udp, size_t count, double fps) {
    const auto endpoint = start(player, udp);
    auto sender = std::async(std::launch::async, [&] { net::sendStream(endpoint, input, fps, count); });
    std::unique_ptr<Surface> frame;
    waitFor(player, [&] { return player.take(frame); });
    const bool live = sender.wait_for(0ms) != std::future_status::ready;
    sender.get();
    waitFor(player, [&] { return player.liveStatus().ended; }, 30);
    player.take(frame);
    const auto status = player.liveStatus();
    std::printf("%s %dx%d received=%zu decoded=%zu lost=%zu dropped=%zu skipped=%zu "
                "invalid=%zu errors=%zu preview_skipped=%zu live=%d\n",
                udp ? "UDP" : "TCP", frame->width, frame->height, status.input.frames,
                status.decoded, status.input.lost, status.input.dropped, status.skipped,
                status.input.invalid, status.decodeErrors, status.previewSkipped, int(live));
    require(status.input.frames == count && status.decoded == count && !status.input.lost &&
            !status.input.dropped && !status.skipped && !status.input.invalid && !status.decodeErrors,
            "Frame count mismatch");
    require(status.input.bytes == size_t(input.data(count) - input.data(0)), "Byte count mismatch");
    require(frame->index == count - 1 && frame->codec == input.sequence().codec &&
            frame->cumulative.frames == count, "Incorrect final frame");
    if (fps > 0 && count / fps >= 1) require(live, "Playback did not start before the sender finished");

    if (reference) {
        require(reference->width == frame->width && reference->height == frame->height &&
                reference->backend == frame->backend &&
                !std::memcmp(reference->pixels.get(), frame->pixels.get(), size_t(frame->width) * frame->height * 4),
                "Pixels differ from file decoder");
        std::puts("Last frame matches continuous file playback");
    }
}
} // namespace

int wmain(int argc, wchar_t **argv) try {
    protocol();
    require(argc >= 2, "network_test.exe file [frames] [fps] [tcp|udp]");
    const hevc::Stream input(argv[1]);
    Playback player(HWND_MESSAGE);
    if (argc == 3 && std::wstring(argv[2]) == L"faults") {
        buffering();
        faults(player, input);
        return 0;
    }
    if (argc == 3 && std::wstring(argv[2]) == L"stress") {
        overload(input, false);
        overload(input, true);
        reconnectSender(player, input);
        return 0;
    }
    if (argc == 3 && std::wstring(argv[2]) == L"fast") {
        fastSource(player, input, false);
        fastSource(player, input, true);
        return 0;
    }
    const size_t count = argc > 2 ? std::stoull(argv[2]) : input.size();
    const double fps = argc > 3 ? std::stod(argv[3]) : 60;
    const std::wstring mode = argc > 4 ? argv[4] : L"both";
    require(count && count <= input.size(), "Invalid test length");
    // Match the same decode history. With the HiSi SDK a fresh channel at
    // the last IDR can produce different pixels from continuous playback.
    std::unique_ptr<Surface> reference;
    if (count == input.size() || input.restart(count, hevc::Backend::FFmpeg) == count) {
        player.request(argv[1], 0);
        for (size_t i = 0; i < count; ++i)
            waitFor(player, [&] { return player.take(reference); });
        require(reference->index == count - 1, "Unexpected local frame number");
    }
    // Cancel an idle listener before opening a new one.
    start(player, false);
    player.stop();
    if (mode != L"udp") loopback(player, input, reference.get(), false, count, fps);
    if (mode != L"tcp") loopback(player, input, reference.get(), true, count, fps);
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
