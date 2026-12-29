#include <winsock2.h>
#include "playback.h"
#include "recording.h"
#include <cstdio>
#include <cstring>
#include <stdexcept>

namespace {
using namespace std::chrono_literals;
using Bytes = std::vector<uint8_t>;

void require(bool ok, const char *why) {
    if (!ok) throw std::runtime_error(why);
}

// A deliberately unrelated test format: 2-byte size, 1-byte frame number,
// elementary payload. No HVS headers, checksums, key flags or trailers.
class TestParser final : public net::ProtocolParser {
    net::FrameEvents &output;
    bool started = false;
public:
    explicit TestParser(net::FrameEvents &events) : output(events) {}
    bool stream(const net::ReadBytes &read) override {
        for (;;) {
            uint8_t header[3];
            auto rc = read(header, sizeof header, true);
            if (rc == net::Read::Idle) continue;
            if (rc != net::Read::Data) return false;
            size_t bytes = size_t(header[0]) * 256 + header[1];
            if (!bytes) return true;
            Bytes data(bytes);
            if (read(data.data(), bytes, false) != net::Read::Data) return false;
            output.enqueue({header[2], false, std::move(data)});
        }
    }
    void datagram(net::Peer, const uint8_t *p, size_t n, net::Time) override {
        if (n < 3 || n - 3 != size_t(p[0]) * 256 + p[1]) return output.loss(0, 1);
        if (!started) { output.begin(); started = true; }
        if (n == 3) { output.finish(false); started = false; }
        else output.enqueue({p[2], false, Bytes(p + 3, p + n)});
    }
    void tick(net::Time) override {}
};

class TestOutput final : public ImageOutput {
public:
    mutable std::atomic_uint converted{0};
    void convert(const hevc::Frame &f, Surface &surface) const override {
        bgraOutput().convert(f, surface);
        ++converted;
    }
    void present(HDC, const Surface &, int, int, int, int) const override {}
};

template<class Predicate>
void wait(Playback &player, Predicate ready) {
    auto end = std::chrono::steady_clock::now() + 5s;
    while (!ready()) {
        if (!player.error().empty()) throw std::runtime_error(player.error());
        require(std::chrono::steady_clock::now() < end, "pipeline timeout");
        std::this_thread::sleep_for(2ms);
    }
}

struct Peer {
    SOCKET fd;
    Peer(bool udp, uint16_t port) : fd(socket(AF_INET, udp ? SOCK_DGRAM : SOCK_STREAM, 0)) {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons(port);
        require(!connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof address), "connect failed");
    }
    ~Peer() { closesocket(fd); }
    void sendUnit(const hevc::Stream &input, size_t i) const {
        const auto length = i < input.size() ? input.length(i) : 0;
        Bytes record{uint8_t(length >> 8), uint8_t(length), uint8_t(i)};
        if (length) record.insert(record.end(), input.data(i), input.data(i) + length);
        auto n = send(fd, reinterpret_cast<const char *>(record.data()), int(record.size()), 0);
        require(n == int(record.size()), "send failed");
    }
};

void replayCustom(const hevc::Stream &input, bool udp) {
    namespace fs = std::filesystem;
    const auto folder = fs::temp_directory_path() /
        (L"protocol-replay-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(udp));
    require(fs::create_directory(folder), "Temporary recording folder already exists");
    auto factory = [](net::FrameEvents &events) { return std::make_unique<TestParser>(events); };
    {
        auto recorder = std::make_shared<video::Recorder>(folder, udp);
        recorder->set(true, false);
        Playback player(HWND_MESSAGE);
        player.listen({udp, L"127.0.0.1", 0}, hevc::Backend::FFmpeg, factory, recorder);
        wait(player, [&] { return player.liveStatus().input.port; });
        Peer peer(udp, player.liveStatus().input.port);
        for (size_t i = 0; i <= input.size(); ++i) peer.sendUnit(input, i);
        wait(player, [&] { return player.liveStatus().ended; });
    }
    fs::path raw;
    for (const auto &entry : fs::directory_iterator(folder)) raw = entry.path();
    require(raw.extension() == L".vraw", "Missing custom protocol capture");
    {
        Playback player(HWND_MESSAGE);
        player.replay(raw, hevc::Backend::FFmpeg, factory);
        wait(player, [&] { return player.liveStatus().finished; });
        const auto stats = player.liveStatus();
        require(stats.decoded == input.size() && !stats.decodeErrors && stats.input.connections == 1,
                "Replay bypassed the selected protocol parser");
    }
    fs::remove(raw);
    fs::remove(folder);
}

void run(const hevc::Stream &input, bool udp, hevc::Backend backend) {
    TestOutput output;
    Playback player(HWND_MESSAGE, output);
    player.listen({udp, L"127.0.0.1", 0}, backend,
        [](net::FrameEvents &events) { return std::make_unique<TestParser>(events); });
    wait(player, [&] { return player.liveStatus().input.port; });
    const auto port = player.liveStatus().input.port;
    for (size_t round = 0; round < 2; ++round) {
        Peer peer(udp, port);
        // A gap before picture 2 and a mid-GOP reconnect must both recover at 4.
        for (size_t i = round ? 2 : 0; i <= input.size(); ++i)
            if (i != 1) peer.sendUnit(input, i);
        wait(player, [&] {
            const auto live = player.liveStatus();
            return live.ended && live.input.connections == round + 1;
        });
        auto live = player.liveStatus();
        std::unique_ptr<Surface> frame;
        require(player.take(frame) && frame->index == 11 && frame->codec == hevc::Codec::AV1 &&
                frame->backend == backend && frame->pixels && frame->width == 160 && frame->height == 96,
                "wrong decoder or display");
        require(!live.decodeErrors && live.skipped == (round + 1) * 2 && live.decoded == 9 + round * 8 &&
                output.converted.load() > 0, "incorrect AV1 recovery");
    }
}

void seekAndPresent(const wchar_t *path) {
    TestOutput output;
    Playback player(HWND_MESSAGE, output);
    std::unique_ptr<Surface> surface;
    player.request(path, 7);
    wait(player, [&] { return player.take(surface); });
    require(surface->index == 7 && surface->total == 12 && surface->groups == 3 &&
            surface->codec == hevc::Codec::AV1 && surface->backend == hevc::Backend::FFmpeg,
            "AV1 seek or automatic backend selection failed");

    // Exercise the actual display adapter on an off-screen top-down DIB.
    BITMAPINFO info{};
    auto &header = info.bmiHeader;
    header.biSize = sizeof(header);
    header.biWidth = surface->width;
    header.biHeight = -surface->height;
    header.biPlanes = 1;
    header.biBitCount = 32;
    void *bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    auto bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    require(dc && bitmap && bits, "off-screen display setup failed");
    auto previous = SelectObject(dc, bitmap);
    bgraOutput().present(dc, *surface, 0, 0, surface->width, surface->height);
    GdiFlush();
    const size_t center = size_t(surface->height / 2 * surface->width + surface->width / 2) * 4;
    const bool matches = !std::memcmp(static_cast<uint8_t *>(bits) + center, surface->pixels.get() + center, 3);
    SelectObject(dc, previous);
    DeleteObject(bitmap);
    DeleteDC(dc);
    require(matches, "displayed pixels do not match BGRA surface");
}

void indexTests(const hevc::Stream &stream) {
    require(stream.size() == 12 && stream.repeatable() && stream.restart(7) == 4 &&
            stream.groups(hevc::Backend::FFmpeg) == std::vector<size_t>{0,4,8}, "bad AV1 index");
    Bytes ivf(32);
    std::memcpy(ivf.data(), "DKIF", 4);
    ivf[6] = 32;
    std::memcpy(ivf.data() + 8, "AV01", 4);
    ivf[16] = 25;
    ivf[20] = 1;
    for (size_t i = 0; i < stream.size(); ++i) {
        const auto n = ivf.size();
        ivf.resize(n + 12);
        ivf[n] = uint8_t(stream.length(i));
        ivf[n + 1] = uint8_t(stream.length(i) >> 8);
        ivf.insert(ivf.end(), stream.data(i), stream.data(i + 1));
    }
    hevc::Stream parsed(ivf.data(), ivf.size());
    require(parsed.sequence().fps == 25 && parsed.size() == stream.size() &&
            parsed.bytes() == stream.bytes() && !std::memcmp(parsed.data(0), stream.data(0), stream.bytes()),
            "IVF metadata leaked into payload");
    auto reject = [](const Bytes &b) {
        try { hevc::Stream invalid(b.data(), b.size()); }
        catch (const std::runtime_error &) { return; }
        throw std::runtime_error("invalid AV1 accepted");
    };
    ivf.pop_back();
    reject(ivf);
    ivf[8] = 'V';
    reject(ivf);
    reject({0x12,0,0x0a,0xff,0xff});
    reject({0x12,0,0x32,0x02,0x10,0});
    reject({0x0a,1,0,0x32,1,0x10});
}
} // namespace

int wmain(int argc, wchar_t **argv) try {
    require(argc == 2, "provide test video");
    WSADATA data{};
    require(!WSAStartup(MAKEWORD(2,2), &data), "WSAStartup failed");
    hevc::Stream input(argv[1]);
    indexTests(input);
    seekAndPresent(argv[1]);
    for (bool udp : {false, true}) {
        replayCustom(input, udp);
        run(input, udp, hevc::Backend::FFmpeg);
        for (const auto &gpu : hevc::gpuAdapters()) {
            if (gpu.supports(8, hevc::Codec::AV1)) {
                run(input, udp, {hevc::Backend::D3D11, gpu.index});
                break;
            }
        }
    }
    WSACleanup();
    std::puts("AV1 parser injection, display, frame gap and reconnect passed");
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
