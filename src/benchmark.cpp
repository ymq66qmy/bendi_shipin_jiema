#include "decoder.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <optional>
#include <stdexcept>
#include <string>
#include <windows.h>

#include <array>
#include <cstring>
#include <nmmintrin.h>

namespace {
using Clock = std::chrono::steady_clock;

double elapsed(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

// CRC32C covers the visible Y, U and V samples. Ignore SDK stride padding.
#ifdef __GNUC__
__attribute__((target("sse4.2")))
#endif
uint32_t crcHardware(uint32_t crc, const uint8_t *p, size_t bytes) {
    while (bytes >= 8) {
        uint64_t v;
        std::memcpy(&v, p, 8);
        crc = static_cast<uint32_t>(_mm_crc32_u64(crc, v));
        p += 8;
        bytes -= 8;
    }
    while (bytes--) crc = _mm_crc32_u8(crc, *p++);
    return crc;
}

uint32_t crcSoftware(uint32_t crc, const uint8_t *p, size_t bytes) {
    static const auto table = [] {
        std::array<uint32_t, 256> entries{};
        for (unsigned i = 0; i < entries.size(); ++i) {
            uint32_t c = i;
            for (int j = 0; j < 8; ++j) c = (c >> 1) ^ (c & 1 ? 0x82f63b78u : 0);
            entries[i] = c;
        }
        return entries;
    }();
    while (bytes--) crc = table[(crc ^ *p++) & 255] ^ (crc >> 8);
    return crc;
}

uint32_t checksum(const hevc::Frame &f) {
    static const auto update = IsProcessorFeaturePresent(PF_SSE4_2_INSTRUCTIONS_AVAILABLE)
                                   ? crcHardware : crcSoftware;
    uint32_t crc = UINT32_MAX;
    const unsigned bytes = f.depth > 8 ? 2 : 1;
    for (int i = 0; i < 3; ++i) {
        const auto w = i ? (f.width + 1) / 2 : f.width;
        const auto h = i ? (f.height + 1) / 2 : f.height;
        for (unsigned y = 0; y < h; ++y)
            crc = update(crc, f.planes[i] + size_t(y) * f.stride[i] * bytes, w * bytes);
    }
    return ~crc;
}

void verify(const hevc::Stream &stream, hevc::Options opt) {
    std::vector<uint32_t> reference(stream.size());
    const hevc::Backend referenceDecoder = opt.backend == hevc::Backend::HiSi
        ? hevc::Backend::HiSi : hevc::Backend::FFmpeg;
    hevc::decode(stream, {1, 1, referenceDecoder}, [&](const hevc::Picture &picture) {
        reference[picture.number] = checksum(picture.frame);
        return true;
    });
    hevc::decode(stream, opt, [&](const hevc::Picture &picture) {
        if (reference[picture.number] != checksum(picture.frame))
            throw std::runtime_error("Pixel mismatch at frame " + std::to_string(picture.number + 1));
        return true;
    });
}

unsigned number(const std::wstring &str, unsigned max) {
    size_t n = 0;
    const auto value = std::stoul(str, &n);
    if (n != str.size() || !value || value > max) throw std::runtime_error("Invalid option value");
    return static_cast<unsigned>(value);
}
} // namespace

int wmain(int argc, wchar_t **argv) try {
    SetConsoleOutputCP(CP_UTF8);
    std::filesystem::path path;
    hevc::Options opt;
    bool check = false;
    bool versionOnly = false;
    bool explicitDecoder = false;
    unsigned repeat = 1;
    std::vector<int> adapters;
    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        if (arg == L"-i" && i + 1 < argc) path = argv[++i];
        else if (arg == L"--jobs" && i + 1 < argc) opt.jobs = number(argv[++i], 20);
        else if (arg == L"--threads" && i + 1 < argc) opt.threads = number(argv[++i], 32);
        else if (arg == L"--decoder" && i + 1 < argc) {
            explicitDecoder = true;
            const std::wstring name = argv[++i];
            if (name == L"hisi") opt.backend = hevc::Backend::HiSi;
            else if (name == L"ffmpeg") opt.backend = hevc::Backend::FFmpeg;
            else if (name == L"ffmpeg-plain") opt.backend = hevc::Backend::FFmpegPlain;
            else if (name == L"gpu") opt.backend = hevc::Backend::D3D11;
            else if (name == L"hybrid") opt.backend = hevc::Backend::Hybrid;
            else throw std::runtime_error("Expected --decoder hisi, ffmpeg, ffmpeg-plain, gpu or hybrid");
        }
        else if (arg == L"--list-gpus") {
            for (const auto &gpu : hevc::gpuAdapters())
                std::printf("GPU %d: %s  HEVC Main=%s Main10=%s AVC=%s AV1_8=%s AV1_10=%s\n", gpu.index,
                            std::filesystem::path(gpu.name).u8string().c_str(),
                            gpu.main ? "yes" : "no", gpu.main10 ? "yes" : "no", gpu.avc ? "yes" : "no",
                            gpu.av1 ? "yes" : "no", gpu.av1_10 ? "yes" : "no");
            if (hevc::gpuAdapters().empty()) std::puts("No D3D11 video adapters available");
            return 0;
        }
        else if (arg == L"--adapter" && i + 1 < argc) {
            const std::wstring value(argv[++i]);
            adapters.push_back(value == L"0" ? 0 : int(number(value, 65535)));
        }
        else if (arg == L"--version") versionOnly = true;
        else if (arg == L"--repeat" && i + 1 < argc) repeat = number(argv[++i], 1000);
        else if (arg == L"--gpu-sessions" && i + 1 < argc) opt.gpuSessions = number(argv[++i], 4);
        else if (arg == L"--gpu-resident") opt.gpuResident = true;
        else if (arg == L"--verify") check = true;
        else throw std::runtime_error("Invalid arguments. Run decoder.exe for usage.");
    }
    if (path.empty() && !versionOnly) {
        std::puts("decoder.exe -i input.h265|.h264|.ivf|.obu [--decoder hisi|ffmpeg|ffmpeg-plain|gpu|hybrid] [--adapter INDEX]... [--jobs N] [--threads N] [--gpu-sessions N] [--gpu-resident] [--repeat N] [--verify] [--version] [--list-gpus]");
        return 2;
    }
    if (opt.jobs * opt.threads > 64) throw std::runtime_error("Too many threads");
    if (!opt.backend.gpu() && !adapters.empty()) throw std::runtime_error("--adapter requires --decoder gpu or hybrid");
    std::optional<hevc::Stream> input;
    const auto start = Clock::now();
    if (!versionOnly) input.emplace(path);
    const double read = elapsed(start);
    if (input && input->sequence().codec != hevc::Codec::HEVC && !explicitDecoder)
        opt.backend = hevc::Backend::FFmpeg;
    if ((opt.gpuResident || opt.gpuSessions > 1) && opt.backend.mode != hevc::Backend::D3D11)
        throw std::runtime_error("--gpu-resident and --gpu-sessions require --decoder gpu");
    if (opt.backend == hevc::Backend::HiSi && opt.threads > 2)
        throw std::runtime_error("HiSi supports --threads 1 or 2");
    if (opt.backend.gpu()) {
        if (adapters.empty()) {
            for (const auto &gpu : hevc::gpuAdapters())
                if (input ? gpu.supports(input->sequence().depth, input->sequence().codec) : gpu.supports() || gpu.avc || gpu.av1 || gpu.av1_10)
                    { adapters.push_back(gpu.index); break; }
            if (adapters.empty()) {
                std::fputs("No compatible GPU available for this video\n", stderr);
                return 77;
            }
        }
        std::sort(adapters.begin(), adapters.end());
        opt.backend.adapters = adapters;
    }
    const auto version = hevc::backendVersion(opt.backend);
    std::printf("%s %s\n", hevc::backendName(opt.backend), version.c_str());
    for (int adapter : adapters)
        std::printf("GPU %d: %s\n", adapter, std::filesystem::path(hevc::gpuAdapter(adapter)->name).u8string().c_str());
    if (versionOnly) return 0;
    const auto &stream = *input;
    std::printf("codec=%s\n", hevc::codecName(stream.sequence().codec));
    std::vector<double> times;
    hevc::Result result;
    for (unsigned i = 0; i < repeat; ++i) {
        const auto t = Clock::now();
        result = hevc::decode(stream, opt);
        times.push_back(elapsed(t));
        if (opt.backend.combined())
            std::printf("run=%u cpu_frames=%zu gpu_frames=%zu ms=%.3f\n", i + 1,
                        result.frames - result.gpuFrames, result.gpuFrames, times.back());
    }
    std::sort(times.begin(), times.end());
    const double ms = (times[repeat / 2] + times[(repeat - 1) / 2]) * 0.5;
    if (check) {
        auto verifyOptions = opt;
        verifyOptions.gpuResident = false;
        verify(stream, verifyOptions);
    }
    std::printf("%s %s jobs=%u threads=%u groups=%zu runs=%u\n",
                path.filename().u8string().c_str(), hevc::backendName(opt.backend),
                result.jobs, result.threads, stream.groups(opt.backend).size(), repeat);
    std::printf("%dx%d frames=%zu decode_ms=%.3f fps=%.2f read_index_ms=%.3f total_ms=%.3f",
                result.width, result.height, result.frames, ms, 1000 * result.frames / ms,
                read, read + ms);
    if (result.fps > 0) std::printf(" source_fps=%.3f", result.fps);
    else std::printf(" source_fps=unknown");
    if (opt.gpuResident) std::printf(" output=gpu-resident");
    if (check) std::printf(" verified=%zu", result.frames);
    std::puts("");
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "Decode failed: %s\n", e.what());
    return 1;
}
