#include "channel.h"
#include "ss_h265dec_api.h"
#include <cstdlib>
#include <cstdio>

namespace hevc {
using std::runtime_error;

std::string hisiVersion() {
    IVIDEO_ALG_VERSION_STRU version{};
    if (SS_H265D_GetVersion(&version) != IH265D_OK) return "unknown";
    version.cVersionChar[sizeof(version.cVersionChar) - 1] = 0;
    version.cReleaseTime[sizeof(version.cReleaseTime) - 1] = 0;
    return std::string(reinterpret_cast<char *>(version.cVersionChar)) + " (" +
           reinterpret_cast<char *>(version.cReleaseTime) + ")";
}

namespace {
void *allocate(UINT32, UINT32 bytes) { return std::malloc(bytes); }
void release(UINT32, void *p) { std::free(p); }
void logMessage(UINT32, IVIDEO_ALG_LOG_LEVEL, INT8 *, ...) {}

[[noreturn]] void fail(const char *where, INT32 code) {
    char msg[96];
    std::snprintf(msg, sizeof msg, "HiSi %s failed (0x%08x)", where, unsigned(code));
    throw runtime_error(msg);
}

class HiSi final : public Channel {
    IH265DEC_HANDLE handle = nullptr;
    IH265DEC_OUTARGS out{};

public:
    HiSi(const Sequence &s, unsigned channel, bool multi, const Sink &sink) : Channel(s, sink) {
        IH265D_INIT_PARAM init{};
        init.uiChannelID = channel;
        init.iMaxWidth = s.width;
        init.iMaxHeight = s.height;
        init.iMaxRefNum = s.references;
        init.uiBitDepth = s.depth;
        init.iMaxVPSNum = 16;
        init.iMaxSPSNum = 16;
        init.iMaxPPSNum = 64;
        init.eThreadType = multi ? IH265D_MULTI_THREAD : IH265D_SINGLE_THREAD;
        init.eOutputOrder = IH265D_DISPLAY_ORDER;
        init.MallocFxn = allocate;
        init.FreeFxn = release;
        init.LogFxn = logMessage;
        const auto rc = SS_H265D_Create(&handle, &init);
        if (rc != IH265D_OK) fail("SS_H265D_Create", rc);
    }

    ~HiSi() override { SS_H265D_Delete(handle); }

    bool submit(const uint8_t *data, size_t bytes, size_t index) override {
        const auto &s = sequence;
        const bool drain = !bytes;
        IH265DEC_INARGS in{};
        in.eDecodeMode = drain ? IH265D_DECODE_END : IH265D_DECODE;
        in.pStream = const_cast<UINT8 *>(data);
        if (!drain) {
            if (bytes > UINT32_MAX) throw runtime_error("Oversize access unit");
            in.uiStreamLen = static_cast<UINT32>(bytes);
            in.uiTimeStamp = index;
        }

        for (;;) {
            out.uiBytsConsumed = 0;
            out.eDecodeStatus = IH265D_STATUS_ERR_HANDLE;
            const auto rc = SS_H265D_DecodeFrame(handle, &in, &out);
            if (rc != IH265D_OK && rc != IH265D_NEED_MORE_BITS) fail("SS_H265D_DecodeFrame", rc);
            if (out.uiBytsConsumed > in.uiStreamLen) throw runtime_error("Invalid HiSi input offset");
            in.pStream += out.uiBytsConsumed;
            in.uiStreamLen -= out.uiBytsConsumed;
            if (out.eDecodeStatus == IH265D_STATUS_NEED_MORE_BITS) {
                if (drain || in.uiStreamLen) throw runtime_error("Incomplete HEVC access unit");
                return true;
            }
            if (out.eDecodeStatus == IH265D_STATUS_NO_PICTURE) {
                if (!drain) throw runtime_error("Missing decoded frames");
                return true;
            }
            if (out.eDecodeStatus != IH265D_STATUS_GETDISPLAY || out.bIsError)
                throw runtime_error("Invalid HiSi output picture");
            const auto w = out.uiDecWidth, h = out.uiDecHeight;
            if (!w || !h || w > s.width || h > s.height || out.uiYStride < w ||
                out.uiUVStride < (w + 1) / 2 || !out.pucOutYUV[0] || !out.pucOutYUV[1] ||
                !out.pucOutYUV[2] || out.uiBitDepthC != out.uiBitDepthY ||
                (out.uiBitDepthY != 8 && out.uiBitDepthY != 10))
                throw runtime_error("Invalid HiSi YUV format");
            Frame frame{{out.pucOutYUV[0], out.pucOutYUV[1], out.pucOutYUV[2]},
                        {out.uiYStride, out.uiUVStride, out.uiUVStride},
                        w, h, out.uiBitDepthY, s.matrix, s.fullRange};
            if (!display(frame)) return false;
        }
    }
};
} // namespace

std::unique_ptr<Channel> makeHiSi(const Sequence &s, const Options &opt, const Sink &sink,
                                   unsigned channel) {
    if (s.codec != Codec::HEVC) throw runtime_error("HiSi SDK only supports H.265");
    return std::make_unique<HiSi>(s, channel, opt.threads == 2, sink);
}
} // namespace hevc
