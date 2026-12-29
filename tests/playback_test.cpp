#include "playback.h"
#include "settings.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <stdexcept>

namespace {
void require(bool ok, const char *message) {
    if (!ok) throw std::runtime_error(message);
}

void testDecodeRate() {
    using namespace std::chrono_literals;
    const std::chrono::steady_clock::time_point start{};
    DecodeSample sample;
    require(!sample.estimatedFps(), "Empty sample displayed a speed");
    sample.add(2ms);
    sample.add(3ms);
    sample.add(10ms);
    require(sample.frames == 3 && sample.milliseconds() == 15 && sample.estimatedFps() == 200,
            "Expected three frames per 15 ms to yield 200 frames per second");
    DecodeRate counter(start);
    counter.record(start + 2ms, 2ms);
    counter.record(start + 999ms, 3ms);
    require(!counter.lastSecond(start + 999ms).estimatedFps(), "Published an incomplete second");
    counter.record(start + 1s, 10ms);
    auto first = counter.lastSecond(start + 1s);
    require(first.frames == 2 && first.milliseconds() == 5, "Incorrect first-second sample");
    require(first.estimatedFps() == 400, "Expected two frames per five ms of decoder work");
    require(counter.lastSecond(start + 1999ms).estimatedFps() == 400, "Reading changed the sampling interval");
    auto second = counter.lastSecond(start + 2070ms);
    require(second.frames == 1 && second.milliseconds() == 10, "Samples accumulated across seconds");
    require(second.estimatedFps() == 100, "Rate includes an older interval");
    require(!counter.lastSecond(start + 3s).estimatedFps(), "Timer delay moved the boundary");
    counter.record(start + 3200ms, 10ms);
    counter.record(start + 5500ms, 4ms);
    require(!counter.lastSecond(start + 5500ms).estimatedFps(), "Stale count after idle interval");
    require(counter.lastSecond(start + 6s).estimatedFps() == 250, "Lost first frame after idle interval");
}
} // namespace

int wmain(int argc, wchar_t **argv) try {
    testDecodeRate();
    require(argc == 2, "Expected path to sample directory");
    const std::filesystem::path root(argv[1]);
    const auto test = root / "test.h265";
    const auto bunny = root / "bigbuckbunny_480x272.h265";
    PlaybackFps fps;
    constexpr double ntsc = 30000.0 / 1001;
    require(fps.effective(ntsc) == 25 && fps.effective(0) == 25, "Expected fixed 25 fps at startup");
    fps.fixed = 50;
    require(fps.effective(ntsc) == 50, "Source replaced fixed frame rate");
    fps.followSource = true;
    require(fps.effective(ntsc) == ntsc && fps.effective(0) == 25, "Wrong automatic frame rate");
    fps.step(false);
    require(fps.effective(ntsc) == 49, "Lost manual frame rate when leaving automatic mode");
    fps.fixed = ntsc;
    fps.step(true);
    require(fps.fixed == 30, "Preset did not step to next integer");
    for (int i = 0; i < 300; ++i) fps.step(false);
    require(fps.fixed == 1, "Frame rate below minimum");
    for (int i = 0; i < 300; ++i) fps.step(true);
    require(fps.fixed == 240, "Frame rate above maximum");
    fps.followSource = true;
    Playback playback(HWND_MESSAGE);
    std::unique_ptr<Surface> frame;
    auto read = [&](size_t index) {
        for (int n = 0; n < 5000; ++n) {
            if (playback.take(frame)) {
                require(frame->index == index, "Stale or out-of-order frame");
                return;
            }
            require(playback.error().empty(), "Unexpected playback error");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        throw std::runtime_error("Timed out waiting for frame");
    };

    // Compare the rendered pixels after a random seek with uninterrupted playback.
    playback.request(test, 0);
    for (size_t i = 0; i <= 44; ++i) read(i);
    const size_t bytes = size_t(frame->width) * frame->height * 4;
    std::vector<unsigned char> reference(frame->pixels.get(), frame->pixels.get() + bytes);
    playback.request(test, 44);
    read(44);
    require(frame->total == 1648 && frame->width == 1280 && frame->height == 720, "Wrong metadata");
    require(frame->fps == 0 && fps.effective(frame->fps) == 25, "Unexpected timing for test.h265");
    require(!std::memcmp(frame->pixels.get(), reference.data(), bytes), "Incorrect seek picture");
    require(frame->backend == hevc::Backend::HiSi && !frame->version.empty(), "HiSi must be default");
#ifdef WITH_FFMPEG
    // Switch with frames from the previous decoder still in flight.
    playback.request(test, 44, false, hevc::Backend::FFmpeg);
    read(44);
    require(frame->backend == hevc::Backend::FFmpeg && !frame->version.empty(), "FFmpeg switch failed");
    require(frame->fps == 0 && fps.effective(frame->fps) == 25, "Decoder switch changed missing timing");
    reference.assign(frame->pixels.get(), frame->pixels.get() + bytes);
    playback.request(test, 0, false, hevc::Backend::FFmpeg);
    for (size_t i = 0; i <= 44; ++i) read(i);
    require(!std::memcmp(frame->pixels.get(), reference.data(), bytes), "Incorrect FFmpeg seek picture");
    playback.request(test, 44, false, hevc::Backend::FFmpegPlain, true);
    read(44);
    require(frame->backend == hevc::Backend::FFmpegPlain && frame->measuredFps.value_or(0) > 0,
            "Plain FFmpeg measurement failed");
    require(!std::memcmp(frame->pixels.get(), reference.data(), bytes), "Plain FFmpeg seek pixels differ");
    playback.request(test, 44, false, hevc::Backend::FFmpeg);
    read(44);
    require(frame->backend == hevc::Backend::FFmpeg && !frame->measuredFps, "Failed to restore FFmpeg auto mode");
    require(!std::memcmp(frame->pixels.get(), reference.data(), bytes), "Switching CPU modes changed the picture");
    for (const auto &gpu : hevc::gpuAdapters()) {
        if (!gpu.supports(8)) continue;
        const hevc::Backend hardware{hevc::Backend::D3D11, gpu.index};
        playback.request(test, 44, false, hardware);
        read(44);
        require(frame->backend == hardware && !frame->measuredFps, "Incorrect GPU selection");
        require(!std::memcmp(frame->pixels.get(), reference.data(), bytes), "GPU seek pixels differ from CPU");
        read(45);
        const hevc::Backend hybrid{hevc::Backend::Hybrid, gpu.index};
        playback.request(test, 44, false, hybrid);
        read(44);
        require(frame->backend == hybrid && !std::memcmp(frame->pixels.get(), reference.data(), bytes),
                "Hybrid seek pixels differ from CPU");
        for (size_t i = 45; i < 106; ++i) read(i);
        playback.request(test, 1646, false, hybrid);
        read(1646);
        read(1647);
        require(frame->backend == hybrid, "Seek in last group lost hybrid selection");
        playback.request(test, 44, false, hybrid, true);
        read(44);
        require(frame->measuredFps && frame->measuredGpuFrames > 0 &&
                frame->measuredGpuFrames < *frame->measuredFps, "Missing CPU or GPU measurement");
        require(!std::memcmp(frame->pixels.get(), reference.data(), bytes), "Measurement changed requested frame");
        if (!std::filesystem::exists(bunny)) continue;
        playback.request(bunny, 0, false, hybrid);
        bool fallback = false;
        for (int i = 0; i < 500 && playback.error(&fallback).empty(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        require(fallback, "Single-group stream should fall back to CPU");
    }
    playback.request(test, 44, false, hevc::Backend::HiSi);
    read(44);
    require(frame->backend == hevc::Backend::HiSi, "Failed to switch back to HiSi");
#endif

    // Extra fixtures are optional in a checkout containing only test.h265.
    if (!std::filesystem::exists(bunny) || !std::filesystem::exists(root / "record.h265") ||
        !std::filesystem::exists(root / "111.h265")) return 0;
    // Replace a full queue and supersede requests while a worker is active.
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    for (size_t i = 0; i < 50; ++i) playback.request(test, i * 31);
    playback.request(bunny, 248);
    read(248);
    read(249);
    require(frame->total == 250 && frame->width == 480 && frame->depth == 8, "File switch failed");
    const auto started = std::chrono::steady_clock::now();
    playback.request(bunny, 90, false, hevc::Backend::HiSi, true);
    read(90);
    require(std::chrono::steady_clock::now() - started >= std::chrono::seconds(1),
            "Full-speed measurement ended too early");
    require(frame->measuredFps.value_or(0) > 0, "No decoded frames in full-speed test");
    const auto measured = frame->measuredFps;
    playback.request(bunny, 4);
    read(4);
    require(frame->measuredFps == measured, "Seek lost benchmark result");
    playback.request(bunny, 12, false, hevc::Backend::HiSi, true);
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    playback.request(root / "111.h265", 0);
    for (int n = 0; n < 500 && playback.error().empty(); ++n)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    require(!playback.error().empty() && !playback.take(frame), "Bad input accepted");
    playback.request(root / "record.h265", 0);
    read(0);
    require(frame->total == 199 && frame->width == 1920 && frame->fps == 25, "Recovery failed");
    require(!frame->measuredFps, "New file inherited previous full-speed measurement");
    require(fps.effective(frame->fps) == frame->fps, "Ignored VUI frame rate");
    for (size_t i = 1; i <= 6; ++i) read(i);
    const size_t recordBytes = size_t(frame->width) * frame->height * 4;
    reference.assign(frame->pixels.get(), frame->pixels.get() + recordBytes);
    playback.request(root / "record.h265", 6);
    read(6);
    require(!std::memcmp(frame->pixels.get(), reference.data(), recordBytes), "All-intra seek mismatch");
#ifdef WITH_FFMPEG
    playback.request(root / "record.h265", 6, false, hevc::Backend::FFmpeg);
    read(6);
    require(frame->backend == hevc::Backend::FFmpeg && frame->cumulative.frames == 1, "Wrong FFmpeg IDR position");
    // A short synthetic 60 fps test pattern with B frames and three IDRs.
    const auto avc = root / "tests" / "avc-sample.264";
    if (!std::filesystem::exists(avc)) return 0;
    playback.request(avc, 0, true, hevc::Backend::HiSi);
    for (size_t i = 0; i <= 17; ++i) read(i);
    require(frame->codec == hevc::Codec::AVC && frame->backend == hevc::Backend::FFmpeg &&
            frame->groups == 3 && frame->total == 24 && frame->fps == 60,
            "Expected automatic AVC detection and FFmpeg selection");
    const size_t avcBytes = size_t(frame->width) * frame->height * 4;
    reference.assign(frame->pixels.get(), frame->pixels.get() + avcBytes);
    playback.request(avc, 17, false, hevc::Backend::FFmpegPlain);
    read(17);
    require(frame->cumulative.frames == 2 && !std::memcmp(frame->pixels.get(), reference.data(), avcBytes),
            "AVC seek or ordering failed");
    playback.request(test, 0, true, hevc::Backend::HiSi);
    read(0);
    require(frame->codec == hevc::Codec::HEVC && frame->backend == hevc::Backend::HiSi,
            "AVC fallback leaked into HEVC");
#endif
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
