#include "playback.h"
#include "protocol.h"
#include "recording.h"
#include "sender.h"
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>

namespace {
namespace fs = std::filesystem;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

void require(bool ok, const char *error) {
    if (!ok) throw std::runtime_error(error);
}

struct Folder {
    fs::path path = fs::temp_directory_path() /
        (L"播放器录制测试-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
         std::to_wstring(Clock::now().time_since_epoch().count()));
    Folder() { require(fs::create_directory(path), "Temporary directory already exists"); }
    ~Folder() {
        std::error_code ec;
        for (const auto &entry : fs::directory_iterator(path, ec)) fs::remove(entry.path(), ec);
        fs::remove(path, ec);
    }
    fs::path file(const wchar_t *ext, const wchar_t *type) const {
        fs::path found;
        for (const auto &entry : fs::directory_iterator(path)) {
            if (entry.path().extension() != ext) continue;
            require(found.empty(), "Unexpected extra recording");
            found = entry.path();
        }
        require(!found.empty() && found.stem().wstring().substr(20) == type, "Wrong timestamp, name or extension");
        return found;
    }
};

template<class Predicate>
void wait(Predicate ready) {
    auto limit = Clock::now() + 6s;
    while (!ready()) {
        require(Clock::now() < limit, "Recording timed out");
        std::this_thread::sleep_for(2ms);
    }
}

LiveStatus replay(const fs::path &raw, size_t count, hevc::Codec codec) {
    Playback player(HWND_MESSAGE);
    player.replay(raw);
    wait([&] { return player.liveStatus().finished || !player.error().empty(); });
    if (!player.error().empty()) throw std::runtime_error(player.error());
    auto live = player.liveStatus();
    std::unique_ptr<Surface> frame;
    require(live.replay && live.ended && !live.decodeErrors && live.decoded == count &&
            player.take(frame) && frame->codec == codec && frame->pixels, "Raw file playback failed");
    return live;
}

void roundTrip(const hevc::Stream &input, const wchar_t *suffix, bool udp, bool legacy) {
    Folder folder;
    const size_t frames = std::min<size_t>(input.size(), 12);
    {
        auto recorder = std::make_shared<video::Recorder>(folder.path, udp);
        recorder->set(true, true);
        Playback player(HWND_MESSAGE);
        net::Endpoint local{udp, L"127.0.0.1", 0};
        player.listen(local, hevc::Backend::HiSi, net::defaultProtocol, recorder);
        wait([&] { return player.liveStatus().input.port != 0; });
        local.port = player.liveStatus().input.port;
        net::sendStream(local, input, 60, frames, legacy);
        wait([&] { return player.liveStatus().ended; });
        require(player.liveStatus().decoded == frames, "Live baseline failed");
        recorder->set(false, false);
    }
    const auto raw = folder.file(L".vraw", L"原始数据");
    const auto clean = folder.file(suffix, L"码流数据");
    hevc::Stream clip(clean);
    const auto length = size_t(input.data(frames) - input.data(0));
    require(fs::file_size(clean) == length && clip.bytes() == length && clip.size() == frames &&
            !std::memcmp(input.data(0), clip.data(0), length), "Elementary payload changed");
    auto stats = replay(raw, frames, input.sequence().codec);
    require(stats.input.frames == frames && !stats.input.invalid && !stats.input.lost,
            "Replayed packets differ from live traffic");
    Playback local(HWND_MESSAGE);
    local.request(clean, 0);
    std::unique_ptr<Surface> surface;
    wait([&] { return local.take(surface); });
    require(surface->codec == input.sequence().codec && surface->total == frames, "Saved stream not playable");

    // A partially written on-disk record is a file error, not an end marker.
    fs::resize_file(raw, fs::file_size(raw) - 1);
    local.replay(raw);
    wait([&] { return !local.error().empty() || local.liveStatus().finished; });
    require(!local.error().empty(), "Truncated capture accepted");
}

void faults(const hevc::Stream &input, bool udp) {
    Folder folder;
    {
        video::Recorder recorder(folder.path, udp);
        recorder.set(true, false);
        const auto now = Clock::now();
        const net::Peer peer{123, 45};
        auto packet = [&](size_t i, bool bad = false) {
            const auto n = uint32_t(input.length(i));
            auto bytes = net::record({uint32_t(i), n, 0, i % 4 ? 0u : net::Independent, 1, 10000,
                                      net::checksum(input.data(i), n)}, input.data(i), udp);
            if (bad) bytes[net::extendedSize] ^= 0xff;
            if (udp) recorder.received({net::Part::Datagram, peer, now}, bytes.data(), bytes.size());
            else {
                recorder.received({net::Part::TcpStart, peer, now}, bytes.data(), 2);
                recorder.received({net::Part::TcpData, peer, now}, bytes.data() + 2, bytes.size() - 2);
            }
        };
        if (!udp) {
            // Enable recording mid-record, then interrupt a partial header and reconnect.
            recorder.received({net::Part::TcpData, peer, now}, input.data(0), 3);
            recorder.received({net::Part::TcpStart, peer, now}, input.data(0), 4);
            recorder.received({net::Part::TcpEnd, peer, now}, nullptr, 0);
        }
        packet(0);
        packet(1, true);
        if (udp) { packet(3); packet(2); packet(2); }
        else { packet(2); packet(3); }
        for (size_t i = 4; i < 12; ++i) packet(i);
        // Stop without an HVS end packet. Tail frames still need to be drained.
        recorder.set(false, false);
    }
    const auto live = replay(folder.file(L".vraw", L"原始数据"), 9, hevc::Codec::AV1);
    require(live.input.invalid == 1 && live.input.lost == 1 && live.skipped == 2 &&
            live.input.connections == (udp ? 1u : 2u), "Damage or reconnect was hidden by recording");
}

void toggles(const hevc::Stream &input) {
    Folder folder;
    {
        video::Recorder recorder(folder.path, false);
        for (unsigned i = 0; i < 12; ++i) {
            if (i == 1) recorder.set(false, true);
            if (i == 7) recorder.set(false, false);
            recorder.parsed({i, false, {input.data(i), input.data(i + 1)}, 0, 1});
        }
    }
    const auto file = folder.file(L".obu", L"码流数据");
    hevc::Stream clip(file);
    require(clip.size() == 3 && !std::memcmp(clip.data(0), input.data(4), clip.bytes()),
            "Mid-GOP recording did not start at the next key");
    // A directory pointing at a file must fail without affecting the listener.
    video::Recorder invalid(file, true);
    invalid.set(true, false);
    invalid.received({net::Part::Datagram, {}, Clock::now()}, input.data(0), 3);
    wait([&] { return !invalid.status().error.empty(); });
    require(!invalid.status().raw, "Recorder did not shut down on write error");
}

void reconnect(const hevc::Stream &input) {
    Folder folder;
    {
        video::Recorder recorder(folder.path, false);
        recorder.set(false, true);
        for (unsigned session = 1; session <= 2; ++session) {
            for (unsigned i = 0; i < 8; ++i) {
                if (i == 1) continue;
                recorder.parsed({i, i % 4 == 0, {input.data(i), input.data(i + 1)}, 0, session});
            }
        }
        // No further input arrives. The idle flush must make both clips readable.
        wait([&] {
            size_t nonempty = 0;
            for (const auto &file : fs::directory_iterator(folder.path))
                if (file.file_size()) ++nonempty;
            return nonempty == 2;
        });
    }
    for (const auto &file : fs::directory_iterator(folder.path)) {
        hevc::Stream clip(file.path());
        require(clip.size() == 5 && clip.restart(1) == 1, "Dependent pictures leaked past a gap");
    }
}
} // namespace

int wmain(int argc, wchar_t **argv) try {
    require(argc == 3, "Expected input path and extension");
    hevc::Stream input(argv[1]);
    for (bool udp : {false, true}) {
        roundTrip(input, argv[2], udp, false);
        if (input.sequence().codec == hevc::Codec::AV1) {
            roundTrip(input, argv[2], udp, true);
            faults(input, udp);
        }
    }
    if (input.sequence().codec == hevc::Codec::AV1) {
        toggles(input);
        reconnect(input);
    }
    std::puts("TCP/UDP recording, elementary payload and capture replay passed");
    return 0;
} catch (const std::exception &error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
}
