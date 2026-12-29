#include "display.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <emmintrin.h>
#include <stdexcept>

namespace {
// Planar 4:2:0 to Windows BGRA. The SDK reports strides in samples,
// including for Main 10 where each sample occupies two bytes.
struct Matrix {
    __m128i y, bu, gu, gv, rv, offset;
    explicit Matrix(const hevc::Frame &f) {
        const bool hd = f.matrix == 1 || (f.matrix == 2 && f.height >= 720);
        const double kr = f.matrix == 9 ? .2627 : hd ? .2126 : .299;
        const double kb = f.matrix == 9 ? .0593 : hd ? .0722 : .114;
        const double kg = 1 - kr - kb;
        const double chroma = f.fullRange ? 1 : 255.0 / 224;
        auto coeff = [](double x) { return _mm_set1_epi16(short(std::lround(x * 8192))); };
        y = coeff(f.fullRange ? 1 : 255.0 / 219);
        bu = coeff(2 * (1 - kb) * chroma);
        gu = coeff(-2 * kb * (1 - kb) / kg * chroma);
        gv = coeff(-2 * kr * (1 - kr) / kg * chroma);
        rv = coeff(2 * (1 - kr) * chroma);
        offset = _mm_set1_epi16(f.fullRange ? 0 : 16 << 6);
    }
};

template<class T>
__m128i samples(const T *p, bool chroma) {
    __m128i v;
    if constexpr (sizeof(T) == 1) {
        if (chroma) {
            int four;
            std::memcpy(&four, p, 4);
            v = _mm_cvtsi32_si128(four);
        } else v = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(p));
        v = _mm_slli_epi16(_mm_unpacklo_epi8(v, _mm_setzero_si128()), 6);
    } else {
        v = chroma ? _mm_loadl_epi64(reinterpret_cast<const __m128i *>(p))
                   : _mm_loadu_si128(reinterpret_cast<const __m128i *>(p));
        v = _mm_slli_epi16(v, 4);
    }
    return chroma ? _mm_sub_epi16(_mm_unpacklo_epi16(v, v), _mm_set1_epi16(128 << 6)) : v;
}

template<class T>
void convertPlanar(const hevc::Frame &f, unsigned char *pixels) {
    const Matrix m(f);
    for (unsigned i = 0; i < f.height; ++i) {
        const auto *y = reinterpret_cast<const T *>(f.planes[0]) + i * f.stride[0];
        const auto *u = reinterpret_cast<const T *>(f.planes[1]) + (i / 2) * f.stride[1];
        const auto *v = reinterpret_cast<const T *>(f.planes[2]) + (i / 2) * f.stride[2];
        auto *row = pixels + size_t(i) * f.width * 4;
        for (unsigned j = 0; j < f.width; j += 8) {
            // Recompute the last full block at the right edge for cropped widths.
            const unsigned x = std::min(j, f.width - 8);
            const auto cb = samples(u + x / 2, true);
            const auto cr = samples(v + x / 2, true);
            const auto luma = _mm_sub_epi16(samples(y + x, false), m.offset);
            const auto base = _mm_add_epi16(_mm_mulhi_epi16(luma, m.y), _mm_set1_epi16(4));
            const auto channel = [&](const __m128i c) {
                auto scaled = _mm_srai_epi16(_mm_add_epi16(base, c), 3);
                return _mm_packus_epi16(scaled, scaled);
            };
            auto blue = channel(_mm_mulhi_epi16(cb, m.bu));
            auto red = channel(_mm_mulhi_epi16(cr, m.rv));
            auto green = channel(_mm_add_epi16(_mm_mulhi_epi16(cb, m.gu), _mm_mulhi_epi16(cr, m.gv)));
            auto bg = _mm_unpacklo_epi8(blue, green);
            auto ra = _mm_unpacklo_epi8(red, _mm_set1_epi8(-1));
            auto *dst = reinterpret_cast<__m128i *>(row + x * 4);
            _mm_storeu_si128(dst, _mm_unpacklo_epi16(bg, ra));
            _mm_storeu_si128(dst + 1, _mm_unpackhi_epi16(bg, ra));
        }
    }
}

class BgraOutput final : public ImageOutput {
public:
    void convert(const hevc::Frame &in, Surface &out) const override {
        if (in.width < 8 || in.width % 2) throw std::runtime_error("Invalid YUV 4:2:0 width");
        const size_t size = size_t(in.width) * in.height * 4;
        if (out.capacity < size) {
            out.pixels.reset(new unsigned char[size]);
            out.capacity = size;
        }
        if (in.depth == 8) convertPlanar<uint8_t>(in, out.pixels.get());
        else convertPlanar<uint16_t>(in, out.pixels.get());
        out.width = in.width;
        out.height = in.height;
        out.depth = in.depth;
        out.format = in.depth == 8 ? L"yuv420p" : L"yuv420p10le";
    }

    void present(HDC dc, const Surface &frame, int x, int y, int w, int h) const override {
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = frame.width;
        bi.bmiHeader.biHeight = -frame.height;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        StretchDIBits(dc, x, y, w, h,
                      0, 0, frame.width, frame.height, frame.pixels.get(), &bi, DIB_RGB_COLORS, SRCCOPY);
    }
};
} // namespace

const ImageOutput &bgraOutput() {
    static const BgraOutput instance;
    return instance;
}
