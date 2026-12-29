#include <winsock2.h>
#include "playback.h"
#include <cstdio>
#include <cstring>
#include <future>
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
        TestPeer stalled(start(player, false));
        stalled.write({'H', 'V'});
        waitFor(player, [&] { return player.liveStatus().input.connected; });
        // Replacing a listener must cancel a blocked partial TCP read.
        TestPeer malformed(start(player, false));
        auto bad = net::record({0, 1, 0, 0}, input.data(0), false);
        bad.back() = 0;
        malformed.write({bad.begin(), bad.begin() + 7});
        std::this_thread::sleep_for(20ms);
        malformed.write({bad.begin() + 7, bad.end()});
        waitFor(player, [&] { return !player.error().empty(); });
        require(player.error().find("tail") != std::string::npos, "Failed to reject corrupt TCP record");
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
    std::printf("%s %dx%d received=%zu decoded=%zu lost=%zu skipped=%zu invalid=%zu live=%d\n",
                udp ? "UDP" : "TCP", frame->width, frame->height, status.input.frames,
                status.decoded, status.input.lost, status.skipped, status.input.invalid, int(live));
    require(status.input.frames == count && status.decoded == count && !status.input.lost &&
            !status.skipped && !status.input.invalid, "Frame count mismatch");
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
        faults(player, input);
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
