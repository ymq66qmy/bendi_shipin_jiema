#pragma once
#include "decoder.h"
#include <optional>
#include <windows.h>

// Time in the calling thread can exclude work performed asynchronously.
// Keep the raw operands together so the UI can distinguish this estimate
// from an unthrottled wall-clock measurement.
struct DecodeSample {
    using Duration = std::chrono::steady_clock::duration;
    size_t frames{};
    Duration work{};

    void add(Duration duration) {
        ++frames;
        work += duration;
    }
    double milliseconds() const {
        return std::chrono::duration<double, std::milli>(work).count();
    }
    std::optional<double> estimatedFps() const {
        if (work.count() <= 0) return std::nullopt;
        return frames / std::chrono::duration<double>(work).count();
    }
    bool operator!=(const DecodeSample &other) const {
        return frames != other.frames || work != other.work;
    }
};

struct Surface {
    hevc::Codec codec = hevc::Codec::HEVC;
    bool filmGrain = false;
    int width{}, height{}, depth{};
    size_t index{}, total{}, bytes{};
    double fps{};
    DecodeSample cumulative;
    std::optional<size_t> measuredFps;
    size_t measuredGpuFrames = 0;
    size_t groups = 0;
    hevc::Backend backend = hevc::Backend::HiSi;
    std::wstring version;
    std::wstring format;
    std::unique_ptr<unsigned char[]> pixels;
    size_t capacity{};
};

// Worker-side conversion writes into a reusable surface. Presentation runs
// on the UI thread and only borrows the completed surface during the call.
class ImageOutput {
public:
    virtual ~ImageOutput() = default;
    virtual void convert(const hevc::Frame &image, Surface &surface) const = 0;
    virtual void present(HDC dc, const Surface &surface, int x, int y, int w, int h) const = 0;
};
const ImageOutput &bgraOutput();
