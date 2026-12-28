#include "decoder.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <windows.h>

extern "C" {
#include <libavutil/crc.h>
#include <libavutil/pixdesc.h>
}

namespace {
using Clock = std::chrono::steady_clock;

double elapsed(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

// Hash all visible samples in component order, ignoring row padding. This
// also compares planar CPU frames with interleaved NV12/P010 from QSV.
uint32_t checksum(const AVFrame &f) {
    auto *desc = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(f.format));
    if (!desc || desc->flags & AV_PIX_FMT_FLAG_HWACCEL)
        throw std::runtime_error("Verification requires CPU-readable frames");
    const auto *table = av_crc_get_table(AV_CRC_32_IEEE_LE);
    uint32_t crc = 0;
    std::vector<uint16_t> row(f.width);
    for (int i = 0; i < desc->nb_components; ++i) {
        const auto &c = desc->comp[i];
        const int w = i ? AV_CEIL_RSHIFT(f.width, desc->log2_chroma_w) : f.width;
        const int h = i ? AV_CEIL_RSHIFT(f.height, desc->log2_chroma_h) : f.height;
        for (int y = 0; y < h; ++y) {
            const auto *p = f.data[c.plane] + y * f.linesize[c.plane] + c.offset;
            if (c.step == 1) {
                crc = av_crc(table, crc, p, w);
            } else if (c.depth == 8) {
                auto *bytes = reinterpret_cast<uint8_t *>(row.data());
                for (int x = 0; x < w; ++x) bytes[x] = p[x * c.step];
                crc = av_crc(table, crc, bytes, w);
            } else {
                const uint8_t *planes[] = {f.data[0], f.data[1], f.data[2], f.data[3]};
                av_read_image_line(row.data(), planes, f.linesize, desc, 0, y, i, w, 0);
                crc = av_crc(table, crc, reinterpret_cast<const uint8_t *>(row.data()), w * 2);
            }
        }
    }
    return crc;
}

void verify(const hevc::Stream &stream, hevc::Options opt) {
    std::vector<uint32_t> reference(stream.size());
    hevc::decode(stream, {1, 1}, [&](const hevc::Picture &picture) {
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
    std::filesystem::path path;
    hevc::Options opt;
    bool check = false;
    unsigned repeat = 1;
    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        if (arg == L"-i" && i + 1 < argc) path = argv[++i];
        else if (arg == L"--jobs" && i + 1 < argc) opt.jobs = number(argv[++i], 64);
        else if (arg == L"--threads" && i + 1 < argc) opt.threads = number(argv[++i], 32);
        else if (arg == L"--repeat" && i + 1 < argc) repeat = number(argv[++i], 1000);
        else if (arg == L"--qsv") opt.qsv = true;
        else if (arg == L"--verify") check = true;
        else throw std::runtime_error("Invalid arguments. Run decoder.exe for usage.");
    }
    if (path.empty()) {
        std::puts("decoder.exe -i input.h265 [--jobs N] [--threads N] [--qsv] [--repeat N] [--verify]");
        return 2;
    }
    if (opt.jobs && opt.threads && opt.jobs * opt.threads > 64)
        throw std::runtime_error("Too many threads");
    SetConsoleOutputCP(CP_UTF8);
    const auto start = Clock::now();
    const hevc::Stream stream(path);
    const double read = elapsed(start);
    std::vector<double> times;
    hevc::Result result;
    for (unsigned i = 0; i < repeat; ++i) {
        const auto t = Clock::now();
        result = hevc::decode(stream, opt);
        times.push_back(elapsed(t));
    }
    std::sort(times.begin(), times.end());
    const double ms = (times[repeat / 2] + times[(repeat - 1) / 2]) * 0.5;
    if (check) verify(stream, opt);
    std::printf("%s %s jobs=%u threads=%u groups=%zu runs=%u\n",
                path.filename().u8string().c_str(), opt.qsv ? "QSV" : "CPU",
                result.jobs, result.threads, stream.groups().size(), repeat);
    std::printf("%dx%d frames=%zu decode_ms=%.3f fps=%.2f read_index_ms=%.3f total_ms=%.3f",
                result.width, result.height, result.frames, ms, 1000 * result.frames / ms,
                read, read + ms);
    if (result.fps > 0) std::printf(" source_fps=%.3f", result.fps);
    else std::printf(" source_fps=unknown");
    if (check) std::printf(" verified=%zu", result.frames);
    std::puts("");
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "Decode failed: %s\n", e.what());
    return 1;
}
