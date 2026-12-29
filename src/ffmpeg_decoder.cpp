#include "channel.h"
#include "av1_units.h"
#include <algorithm>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <windows.h>
#include <d3d11_3.h>
#include <wrl/client.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/cpu.h>
#include <libavutil/hwcontext_d3d11va.h>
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
    IMPORT(util, av_force_cpu_flags);
    IMPORT(util, av_strerror);
    IMPORT(util, av_frame_alloc);
    IMPORT(util, av_frame_free);
    IMPORT(util, av_frame_unref);
    IMPORT(util, av_hwdevice_ctx_create);
    IMPORT(util, av_hwframe_transfer_data);
    IMPORT(codec, avcodec_find_decoder);
    IMPORT(codec, avcodec_find_decoder_by_name);
    IMPORT(codec, av_parser_init);
    IMPORT(codec, av_parser_parse2);
    IMPORT(codec, av_parser_close);
    IMPORT(codec, avcodec_get_hw_config);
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

// av_force_cpu_flags affects the whole FFmpeg runtime. Normal channels can
// overlap, but a plain channel owns the override until its codec is freed.
class CpuDispatch {
    inline static std::shared_mutex mutex;
    std::shared_lock<std::shared_mutex> normal{mutex, std::defer_lock};
    std::unique_lock<std::shared_mutex> plain{mutex, std::defer_lock};
public:
    explicit CpuDispatch(Backend backend) {
        if (backend == Backend::FFmpegPlain) {
            plain.lock();
            api().av_force_cpu_flags(0);
        } else {
            normal.lock();
        }
    }
    ~CpuDispatch() {
        if (plain.owns_lock()) api().av_force_cpu_flags(-1);
    }
};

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

AVPixelFormat hardwareFormat(AVCodecContext *, const AVPixelFormat *formats) {
    for (; *formats != AV_PIX_FMT_NONE; ++formats)
        if (*formats == AV_PIX_FMT_D3D11) return *formats;
    return AV_PIX_FMT_NONE; // Never label a silent software fallback as GPU.
}

AVD3D11VADeviceContext *attachGpu(AVCodecContext *context, const AVCodec *codec, const GpuAdapter &gpu) {
    const auto &av = api();
    for (int i = 0; ; ++i) {
        const auto *cfg = av.avcodec_get_hw_config(codec, i);
        if (!cfg) throw std::runtime_error("FFmpeg D3D11VA unavailable for this codec");
        if (cfg->device_type == AV_HWDEVICE_TYPE_D3D11VA && cfg->pix_fmt == AV_PIX_FMT_D3D11 &&
            (cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX)) break;
    }
    check(av.av_hwdevice_ctx_create(&context->hw_device_ctx, AV_HWDEVICE_TYPE_D3D11VA,
                                   std::to_string(gpu.index).c_str(), nullptr, 0));
    // Verify identity in case the DXGI order changed since the menu was built.
    auto *hw = reinterpret_cast<AVHWDeviceContext *>(context->hw_device_ctx->data);
    auto *hardware = static_cast<AVD3D11VADeviceContext *>(hw->hwctx);
    auto *device = hardware->device;
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc{};
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(dxgi.GetAddressOf()))) ||
        FAILED(dxgi->GetAdapter(&adapter)) || FAILED(adapter->GetDesc(&desc)) ||
        (uint64_t(uint32_t(desc.AdapterLuid.HighPart)) << 32 | desc.AdapterLuid.LowPart) != gpu.luid)
        throw std::runtime_error("Selected GPU changed or was removed");
    context->get_format = hardwareFormat;
    return hardware;
}

class FFmpeg final : public Channel {
    const Api &av = api();
    CpuDispatch dispatch;
    std::unique_ptr<AVCodecContext, Free<AVCodecContext>> context{nullptr, {av.avcodec_free_context}};
    std::unique_ptr<AVPacket, Free<AVPacket>> packet{av.av_packet_alloc(), {av.av_packet_free}};
    std::unique_ptr<AVFrame, Free<AVFrame>> frame{av.av_frame_alloc(), {av.av_frame_free}};
    std::unique_ptr<AVFrame, Free<AVFrame>> download{nullptr, {av.av_frame_free}};
    Microsoft::WRL::ComPtr<ID3D11DeviceContext3> videoQueue;
    std::unique_ptr<void, decltype(&CloseHandle)> videoDone{nullptr, CloseHandle};
    // Keep subsequent pictures in flight before blocking on a GPU readback.
    std::vector<std::unique_ptr<AVFrame, Free<AVFrame>>> surfaces;
    size_t head = 0, queued = 0;
    int allocWidth = 0, allocHeight = 0;
    std::vector<uint8_t> chroma8;
    std::vector<uint16_t> planar10;

    bool displayGpu(const AVFrame &surface) {
        if (surface.format != AV_PIX_FMT_D3D11 || !surface.hw_frames_ctx)
            throw std::runtime_error("Expected D3D11 hardware frame");
        const auto *pool = reinterpret_cast<const AVHWFramesContext *>(surface.hw_frames_ctx->data);
        if (allocWidth != pool->width || allocHeight != pool->height ||
            download->width != surface.width || download->height != surface.height ||
            download->format != pool->sw_format) {
            av.av_frame_unref(download.get());
            allocWidth = pool->width;
            allocHeight = pool->height;
        }
        check(av.av_hwframe_transfer_data(download.get(), &surface, 0));
        const auto &raw = *download;
        const bool ten = raw.format == AV_PIX_FMT_P010LE;
        const unsigned w = surface.width, h = surface.height, cw = (w + 1) / 2, ch = (h + 1) / 2;
        if ((!ten && raw.format != AV_PIX_FMT_NV12) || ten != (sequence.depth == 10) ||
            !w || !h || w > sequence.width || h > sequence.height ||
            !raw.data[0] || !raw.data[1] || raw.linesize[0] < int(w * (ten ? 2 : 1)) ||
            raw.linesize[1] < int(cw * (ten ? 4 : 2)) || raw.height < int(h))
            throw std::runtime_error("Invalid D3D11 NV12/P010 output");
        Frame image{{}, {w, cw, cw}, w, h, ten ? 10u : 8u, unsigned(surface.colorspace),
                    surface.color_range == AVCOL_RANGE_JPEG};
        // Match the planar, low-bit-aligned samples consumed by the shared
        // renderer and CRC verifier. Keep the NV12 luma plane in place.
        if (ten) {
            planar10.resize(size_t(w) * h + 2 * cw * ch);
            auto *y = planar10.data(), *u = y + size_t(w) * h, *v = u + cw * ch;
            for (unsigned r = 0; r < h; ++r) {
                const auto *src = reinterpret_cast<const uint16_t *>(raw.data[0] + r * raw.linesize[0]);
                for (unsigned x = 0; x < w; ++x) y[r * w + x] = src[x] >> 6;
            }
            for (unsigned r = 0; r < ch; ++r) {
                const auto *src = reinterpret_cast<const uint16_t *>(raw.data[1] + r * raw.linesize[1]);
                for (unsigned x = 0; x < cw; ++x) {
                    u[r * cw + x] = src[x * 2] >> 6;
                    v[r * cw + x] = src[x * 2 + 1] >> 6;
                }
            }
            image.planes[0] = reinterpret_cast<const uint8_t *>(y);
            image.planes[1] = reinterpret_cast<const uint8_t *>(u);
            image.planes[2] = reinterpret_cast<const uint8_t *>(v);
        } else {
            chroma8.resize(2 * cw * ch);
            auto *u = chroma8.data(), *v = u + cw * ch;
            for (unsigned r = 0; r < ch; ++r) {
                const auto *src = raw.data[1] + r * raw.linesize[1];
                for (unsigned x = 0; x < cw; ++x) {
                    u[r * cw + x] = src[x * 2];
                    v[r * cw + x] = src[x * 2 + 1];
                }
            }
            image.planes[0] = raw.data[0];
            image.stride[0] = raw.linesize[0];
            image.planes[1] = u;
            image.planes[2] = v;
        }
        return display(image);
    }

    bool readOldest() {
        auto *surface = surfaces[head].get();
        const bool keepGoing = displayGpu(*surface);
        av.av_frame_unref(surface);
        head = (head + 1) % surfaces.size();
        --queued;
        return keepGoing;
    }

public:
    FFmpeg(const Sequence &s, const Options &options, const Sink &sink)
        : Channel(s, sink, options.backend.gpu() ? options.backend.adapters.front() : -1),
          dispatch(options.backend) {
        if (options.backend.gpu() && s.filmGrain)
            throw std::runtime_error("AV1 film grain requires CPU for pixel-accurate playback");
        // The default AV1 decoder is often dav1d. D3D11VA requires the native
        // av1 wrapper; never silently label software frames as hardware output.
        const AVCodec *codec = s.codec == Codec::AV1
            ? av.avcodec_find_decoder_by_name(options.backend.gpu() ? "av1" : "libdav1d")
            : av.avcodec_find_decoder(s.codec == Codec::AVC ? AV_CODEC_ID_H264 : AV_CODEC_ID_HEVC);
        if (!codec && s.codec == Codec::AV1 && !options.backend.gpu())
            codec = av.avcodec_find_decoder_by_name("libaom-av1");
        if (!codec) throw std::runtime_error("FFmpeg video decoder unavailable");
        context.reset(av.avcodec_alloc_context3(codec));
        if (!context || !packet || !frame) throw std::bad_alloc();
        if (options.backend.gpu()) {
            auto *hardware = attachGpu(context.get(), codec, *gpuAdapter(options.backend.adapters.front()));
            if (options.gpuResident) {
                // Let the driver queue work ahead without waiting for a decoder surface.
                context->extra_hw_frames = 8;
                if (FAILED(hardware->device_context->QueryInterface(IID_PPV_ARGS(videoQueue.GetAddressOf()))))
                    throw std::runtime_error("GPU-resident benchmark requires D3D11 video queue synchronization");
                videoDone.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
                if (!videoDone) throw std::runtime_error("Cannot create D3D11 video completion event");
            } else {
                context->extra_hw_frames = 3;
                for (int i = 0; i <= context->extra_hw_frames; ++i) {
                    surfaces.emplace_back(av.av_frame_alloc(), Free<AVFrame>{av.av_frame_free});
                    if (!surfaces.back()) throw std::bad_alloc();
                }
                download.reset(av.av_frame_alloc());
                if (!download) throw std::bad_alloc();
            }
        }
        context->thread_count = int(options.threads);
        context->thread_type = options.backend == Backend::FFmpegPlain ? 0 : FF_THREAD_FRAME;
        context->err_recognition = AV_EF_EXPLODE;
        check(av.avcodec_open2(context.get(), codec, nullptr));
    }

    bool submit(const uint8_t *data, size_t bytes, size_t) override {
        const bool drain = !bytes;
        if (drain) {
            check(av.avcodec_send_packet(context.get(), nullptr));
        } else {
            if (bytes > INT_MAX - AV_INPUT_BUFFER_PADDING_SIZE)
                throw std::runtime_error("Oversize access unit");
            check(av.av_new_packet(packet.get(), int(bytes)));
            std::memcpy(packet->data, data, bytes);
            check(av.avcodec_send_packet(context.get(), packet.get()));
            av.av_packet_unref(packet.get());
        }
        for (;;) {
            const int rc = av.avcodec_receive_frame(context.get(), frame.get());
            if (rc == (drain ? AVERROR_EOF : AVERROR(EAGAIN))) {
                while (drain && queued) {
                    if (!readOldest()) return false;
                }
                if (drain && videoQueue) {
                    // Include completion on the video engine in the timed run.
                    videoQueue->Flush1(D3D11_CONTEXT_TYPE_VIDEO, videoDone.get());
                    if (WaitForSingleObject(videoDone.get(), 10000) != WAIT_OBJECT_0)
                        throw std::runtime_error("D3D11 video completion wait failed");
                }
                return true;
            }
            check(rc);
            const auto &f = *frame;
            if (f.decode_error_flags || (f.flags & AV_FRAME_FLAG_CORRUPT))
                throw std::runtime_error("Corrupt FFmpeg picture");
            if (videoQueue) {
                if (f.format != AV_PIX_FMT_D3D11 || !f.hw_frames_ctx || !f.data[0] ||
                    f.width <= 0 || f.height <= 0)
                    throw std::runtime_error("Expected D3D11 hardware frame");
                if (!display({{}, {}, unsigned(f.width), unsigned(f.height), sequence.depth,
                              unsigned(f.colorspace), f.color_range == AVCOL_RANGE_JPEG})) return false;
                continue;
            }
            if (download) {
                frame.swap(surfaces[(head + queued) % surfaces.size()]);
                if (++queued == surfaces.size() && !readOldest()) return false;
                continue;
            }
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

void Stream::indexAv1() {
    const auto &av = api();
    const auto *codec = av.avcodec_find_decoder(AV_CODEC_ID_AV1);
    if (!codec) throw std::runtime_error("FFmpeg AV1 decoder unavailable");
    std::unique_ptr<AVCodecContext, Free<AVCodecContext>> ctx(av.avcodec_alloc_context3(codec),
                                                           {av.avcodec_free_context});
    std::unique_ptr<AVCodecParserContext, decltype(av.av_parser_close)>
        parser(av.av_parser_init(AV_CODEC_ID_AV1), av.av_parser_close);
    if (!ctx || !parser) throw std::runtime_error("Cannot start AV1 parser");
    parser->flags |= PARSER_FLAG_COMPLETE_FRAMES;
    sequence_.codec = Codec::AV1;
    sequence_.references = 8;
    size_t used = 0;
    sequence_.fps = av1::index(data_.get(), bytes_, [&](size_t offset, size_t bytes, bool key, bool filmGrain) {
        sequence_.filmGrain |= filmGrain;
        if (bytes > INT_MAX - AV_INPUT_BUFFER_PADDING_SIZE) throw std::runtime_error("Oversize AV1 input");
        if (offsets_.empty() && !key) throw std::runtime_error("AV1 requires a sequence header and key frame");
        // Read dimensions/bit depth from the compressed stream, not the file
        // extension, IVF hints or network flags. No pre-decode pass is needed.
        if (key) {
            uint8_t *out = nullptr;
            int n = 0;
            int consumed = av.av_parser_parse2(parser.get(), ctx.get(), &out, &n,
                data_.get() + offset, int(bytes), AV_NOPTS_VALUE, AV_NOPTS_VALUE, offset);
            if (consumed != int(bytes) || n != int(bytes) || parser->key_frame != 1 ||
                parser->width < 8 || parser->height < 8 || parser->width > 16384 || parser->height > 16384)
                throw std::runtime_error("Invalid AV1 key frame");
            if (parser->format != AV_PIX_FMT_YUV420P && parser->format != AV_PIX_FMT_YUV420P10LE)
                throw std::runtime_error("Expected 8/10 bit AV1 4:2:0");
            const unsigned depth = parser->format == AV_PIX_FMT_YUV420P10LE ? 10 : 8;
            if (sequence_.depth && sequence_.depth != depth)
                throw std::runtime_error("Mixed AV1 bit depths in file");
            sequence_.depth = depth;
            sequence_.width = std::max(sequence_.width, unsigned(parser->width));
            sequence_.height = std::max(sequence_.height, unsigned(parser->height));
            groups_.push_back(offsets_.size());
        }
        offsets_.push_back(used);
        if (used != offset) std::memmove(data_.get() + used, data_.get() + offset, bytes);
        used += bytes;
        return true;
    });
    firstIndependent_ = true;
    bytes_ = used;
    std::memset(data_.get() + used, 0, AV_INPUT_BUFFER_PADDING_SIZE);
    offsets_.push_back(used);
}

void Stream::indexAvc() {
    static_assert(AV_INPUT_BUFFER_PADDING_SIZE <= 64);
    const auto &av = api();
    const auto *codec = av.avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!codec) throw std::runtime_error("FFmpeg H.264 decoder unavailable");
    std::unique_ptr<AVCodecContext, Free<AVCodecContext>> ctx(av.avcodec_alloc_context3(codec),
                                                           {av.avcodec_free_context});
    std::unique_ptr<AVCodecParserContext, decltype(av.av_parser_close)>
        parser(av.av_parser_init(AV_CODEC_ID_H264), av.av_parser_close);
    if (!ctx || !parser) throw std::runtime_error("Cannot start H.264 parser");
    sequence_.codec = Codec::AVC;
    size_t pos = 0, begin = 0;
    while (true) {
        uint8_t *packet = nullptr;
        int size = 0;
        const int bytes = int(std::min<size_t>(bytes_ - pos, INT_MAX - AV_INPUT_BUFFER_PADDING_SIZE));
        const int consumed = av.av_parser_parse2(parser.get(), ctx.get(), &packet, &size,
            bytes ? data_.get() + pos : nullptr, bytes, AV_NOPTS_VALUE, AV_NOPTS_VALUE, pos);
        check(consumed);
        if (consumed > bytes || (!consumed && bytes && !size)) throw std::runtime_error("Invalid H.264 input");
        pos += consumed;
        if (!size) {
            if (!bytes) break;
            continue;
        }
        if (size_t(size) > bytes_ - begin || parser->width < 8 || parser->height < 8 ||
            parser->width > 16384 || parser->height > 16384)
            throw std::runtime_error("Invalid H.264 picture or missing SPS");
        if (parser->format != AV_PIX_FMT_YUV420P && parser->format != AV_PIX_FMT_YUVJ420P &&
            parser->format != AV_PIX_FMT_YUV420P10LE)
            throw std::runtime_error("Expected 8/10 bit H.264 4:2:0");
        sequence_.depth = std::max(sequence_.depth, parser->format == AV_PIX_FMT_YUV420P10LE ? 10u : 8u);
        sequence_.width = std::max(sequence_.width, unsigned(parser->width));
        sequence_.height = std::max(sequence_.height, unsigned(parser->height));
        sequence_.references = std::max(sequence_.references, 8u);
        const auto rate = ctx->framerate;
        if (!sequence_.fps && rate.num > 0 && rate.den > 0 && av_q2d(rate) <= 1000)
            sequence_.fps = av_q2d(rate);
        // A key frame can be a recovery point. Require SPS, PPS and an
        // actual IDR together before beginning a new independent channel.
        unsigned headers = 0;
        if (parser->key_frame == 1 || offsets_.empty()) {
            for (int i = 2; i + 1 < size; ++i) {
                if (packet[i] != 1 || packet[i - 1] || packet[i - 2]) continue;
                const int type = packet[i + 1] & 31;
                if (type == 7) headers |= 1;
                if (type == 8) headers |= 2;
                if (type == 5) { headers |= 4; break; }
                if (type == 1) break;
            }
        }
        if (offsets_.empty()) firstIndependent_ = headers == 7;
        if (offsets_.empty() || headers == 7) groups_.push_back(offsets_.size());
        offsets_.push_back(begin);
        begin += size;
    }
    if (begin != bytes_ || offsets_.empty()) throw std::runtime_error("Incomplete H.264 stream");
    offsets_.push_back(bytes_);
}

std::unique_ptr<Channel> makeFFmpeg(const Sequence &s, const Options &options, const Sink &sink) {
    return std::make_unique<FFmpeg>(s, options, sink);
}

std::string ffmpegVersion() {
    return api().av_version_info();
}
} // namespace hevc
