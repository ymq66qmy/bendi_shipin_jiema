#include "channel.h"
#include <cstring>
#include <windows.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
}

namespace hevc {
namespace {
// Resolve only the matching ABI beside the player. Loading FFmpeg lazily lets
// the normal HiSi path work with the entire optional directory removed.
class Library {
    HMODULE handle;
public:
    Library(const wchar_t *name, unsigned major) {
        std::wstring path(32768, 0);
        const auto n = GetModuleFileNameW(nullptr, path.data(), DWORD(path.size()));
        if (!n || n >= path.size()) throw std::runtime_error("Cannot locate FFmpeg directory");
        path.resize(n);
        const auto file = std::filesystem::path(path).parent_path() / L"ffmpeg" /
                          (name + std::wstring(L"-") + std::to_wstring(major) + L".dll");
        handle = LoadLibraryExW(file.c_str(), nullptr,
                                LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!handle) throw std::runtime_error("FFmpeg runtime missing or incompatible: " + file.filename().u8string());
    }
    Library(const Library &) = delete;
    ~Library() { FreeLibrary(handle); }

    template<class Fn> Fn symbol(const char *name) const {
        auto proc = GetProcAddress(handle, name);
        if (!proc) throw std::runtime_error(std::string("Missing FFmpeg symbol: ") + name);
        Fn fn;
        static_assert(sizeof(fn) == sizeof(proc));
        std::memcpy(&fn, &proc, sizeof(fn));
        return fn;
    }
};

struct Api {
    Library util{L"avutil", LIBAVUTIL_VERSION_MAJOR};
    Library codec{L"avcodec", LIBAVCODEC_VERSION_MAJOR};
#define IMPORT(lib, name) decltype(&::name) name = lib.symbol<decltype(&::name)>(#name)
    IMPORT(util, av_version_info);
    IMPORT(util, av_strerror);
    IMPORT(util, av_frame_alloc);
    IMPORT(util, av_frame_free);
    IMPORT(codec, avcodec_find_decoder);
    IMPORT(codec, avcodec_alloc_context3);
    IMPORT(codec, avcodec_free_context);
    IMPORT(codec, avcodec_open2);
    IMPORT(codec, av_packet_alloc);
    IMPORT(codec, av_packet_free);
    IMPORT(codec, av_new_packet);
    IMPORT(codec, av_packet_unref);
    IMPORT(codec, avcodec_send_packet);
    IMPORT(codec, avcodec_receive_frame);
#undef IMPORT
};

const Api &api() {
    static const Api functions;
    return functions;
}

void check(int result) {
    if (result >= 0) return;
    char message[AV_ERROR_MAX_STRING_SIZE]{};
    api().av_strerror(result, message, sizeof message);
    throw std::runtime_error(std::string("FFmpeg: ") + message);
}

template<class T> struct Free {
    void (*freeObject)(T **);
    void operator()(T *p) const { freeObject(&p); }
};

class FFmpeg final : public Channel {
    const Api &av = api();
    std::unique_ptr<AVCodecContext, Free<AVCodecContext>> context{nullptr, {av.avcodec_free_context}};
    std::unique_ptr<AVPacket, Free<AVPacket>> packet{av.av_packet_alloc(), {av.av_packet_free}};
    std::unique_ptr<AVFrame, Free<AVFrame>> frame{av.av_frame_alloc(), {av.av_frame_free}};

public:
    FFmpeg(const Sequence &s, unsigned threads, const Sink &sink) : Channel(s, sink) {
        const AVCodec *codec = av.avcodec_find_decoder(AV_CODEC_ID_HEVC);
        if (!codec) throw std::runtime_error("FFmpeg HEVC decoder unavailable");
        context.reset(av.avcodec_alloc_context3(codec));
        if (!context || !packet || !frame) throw std::bad_alloc();
        context->thread_count = int(threads);
        context->thread_type = FF_THREAD_FRAME;
        context->err_recognition = AV_EF_EXPLODE;
        check(av.avcodec_open2(context.get(), codec, nullptr));
    }

    bool submit(const Stream &stream, size_t index) override {
        const bool drain = index == stream.size();
        if (drain) {
            check(av.avcodec_send_packet(context.get(), nullptr));
        } else {
            const auto bytes = stream.length(index);
            if (bytes > INT_MAX - AV_INPUT_BUFFER_PADDING_SIZE)
                throw std::runtime_error("Oversize access unit");
            check(av.av_new_packet(packet.get(), int(bytes)));
            std::memcpy(packet->data, stream.data(index), bytes);
            check(av.avcodec_send_packet(context.get(), packet.get()));
            av.av_packet_unref(packet.get());
        }
        for (;;) {
            const int rc = av.avcodec_receive_frame(context.get(), frame.get());
            if (rc == (drain ? AVERROR_EOF : AVERROR(EAGAIN))) return true;
            check(rc);
            const auto &f = *frame;
            if (f.decode_error_flags || (f.flags & AV_FRAME_FLAG_CORRUPT))
                throw std::runtime_error("Corrupt FFmpeg picture");
            const bool ten = f.format == AV_PIX_FMT_YUV420P10LE;
            if (!ten && f.format != AV_PIX_FMT_YUV420P && f.format != AV_PIX_FMT_YUVJ420P)
                throw std::runtime_error("Expected planar 8/10 bit YUV 4:2:0");
            const unsigned bytes = ten ? 2 : 1;
            Frame image{{f.data[0], f.data[1], f.data[2]}, {}, unsigned(f.width), unsigned(f.height),
                        ten ? 10u : 8u, unsigned(f.colorspace), f.color_range == AVCOL_RANGE_JPEG};
            for (int i = 0; i < 3; ++i) {
                const unsigned width = i ? (image.width + 1) / 2 : image.width;
                if (!f.data[i] || f.linesize[i] < int(width * bytes) || f.linesize[i] % bytes)
                    throw std::runtime_error("Invalid FFmpeg plane stride");
                image.stride[i] = f.linesize[i] / bytes;
            }
            if (!display(image)) return false;
        }
    }
};
} // namespace

std::unique_ptr<Channel> makeFFmpeg(const Sequence &s, unsigned threads, const Sink &sink) {
    return std::make_unique<FFmpeg>(s, threads, sink);
}

std::string ffmpegVersion() {
    return api().av_version_info();
}
} // namespace hevc
