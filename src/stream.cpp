#include "sequence.h"
#include "av1_units.h"
#include <algorithm>
#include <cstring>
#include <fstream>
#include <stdexcept>

namespace hevc {
using std::runtime_error;

Stream::Stream(const std::filesystem::path &path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) throw runtime_error("Cannot open input file");
    const auto length = file.tellg();
    if (length <= 0) throw runtime_error("Empty or unreadable input");
    bytes_ = static_cast<size_t>(length);
    // Annex B parser lookahead (AV_INPUT_BUFFER_PADDING_SIZE).
    data_.reset(new uint8_t[bytes_ + 64]);
    std::memset(data_.get() + bytes_, 0, 64);
    if (!file.seekg(0).read(reinterpret_cast<char *>(data_.get()), length))
        throw runtime_error("Incomplete read");
    index();
}

Stream::Stream(const uint8_t *data, size_t bytes) : bytes_(bytes) {
    if (!data || !bytes || bytes > SIZE_MAX - 64) throw runtime_error("Invalid input buffer");
    data_.reset(new uint8_t[bytes + 64]);
    std::memcpy(data_.get(), data, bytes);
    std::memset(data_.get() + bytes, 0, 64);
    index();
}

void Stream::index() {
    if (av1::ivf(data_.get(), bytes_) || av1::startsObu(data_.get(), bytes_)) {
#ifdef WITH_FFMPEG
        indexAv1();
        return;
#else
        throw runtime_error("AV1 requires FFmpeg");
#endif
    }
    // Annex B: 00 00 [00] 01, two-byte NAL header, first_slice_segment_in_pic_flag.
    // Prefix SEI and repeated parameter sets belong to the following picture.
    const auto *base = data_.get();
    size_t begin = 0, parameter = 0;
    unsigned kind = 0;
    double vpsFps = 0;
    bool haveSlice = false;
    unsigned headers = 0;
    for (size_t i = 2; i + 3 < bytes(); ++i) {
        const auto *p = static_cast<const uint8_t *>(std::memchr(base + i, 1, bytes() - i - 3));
        if (!p) break;
        i = p - base;
        // An H.264 SPS has nal_ref_idc != 0 and nal_unit_type 7. Detect
        // parameter sets in the stream, independent of the file extension.
        if (!p[-1] && !p[-2] && !sequence_.width && !parameter && offsets_.empty() &&
            (p[1] & 0x9f) == 7 && (p[1] & 0x60)) {
#ifdef WITH_FFMPEG
            indexAvc();
            return;
#else
            throw runtime_error("H.264 requires FFmpeg");
#endif
        }
        if (p[-1] || p[-2] || (p[1] & 128) || !(p[2] & 7)) continue;
        const size_t pos = i - (i >= 3 && !p[-3] ? 3 : 2);
        const unsigned type = p[1] >> 1;
        if (parameter) {
            if (pos <= parameter) throw runtime_error("Empty HEVC parameter set");
            if (kind == 32) {
                const auto rate = vpsRate(base + parameter, pos - parameter);
                if (!vpsFps) vpsFps = rate;
            } else {
                const auto s = parseSps(base + parameter, pos - parameter);
                if (!sequence_.width) sequence_ = s;
                if (!sequence_.fps) sequence_.fps = s.fps;
                sequence_.width = std::max(sequence_.width, s.width);
                sequence_.height = std::max(sequence_.height, s.height);
                sequence_.depth = std::max(sequence_.depth, s.depth);
                sequence_.references = std::max(sequence_.references, s.references);
            }
        }
        kind = type;
        parameter = type == 32 || type == 33 ? i + 3 : 0;
        const bool first = type < 32 && (p[3] & 128);
        const bool prefix = (type >= 32 && type <= 35) || type == 39;
        if (haveSlice && (first || prefix)) {
            begin = pos;
            headers = 0;
            haveSlice = false;
        }
        if (type >= 32 && type <= 34) headers |= 1u << (type - 32);
        if (!first) continue;
        // Only IDR pictures with their own VPS/SPS/PPS can start a fresh decoder.
        // CRA and dependent slices must stay with the preceding group.
        const bool independent = (type == 19 || type == 20) && headers == 7;
        if (offsets_.empty()) firstIndependent_ = independent;
        if (offsets_.empty() || independent)
            groups_.push_back(offsets_.size());
        offsets_.push_back(begin);
        haveSlice = true;
    }
    if (offsets_.empty()) throw runtime_error("No HEVC picture start (check VPS/SPS/PPS and input format)");
    if (!sequence_.width) throw runtime_error("Missing HEVC SPS");
    // Prefer explicit VUI/VPS timing. HiSi may report 60000/1001 even
    // when the VPS has no timing, including on streams with 25 fps VUI.
    if (!sequence_.fps) sequence_.fps = vpsFps;
    offsets_.push_back(bytes());
}

const std::vector<size_t> &Stream::groups(Backend backend) const {
    // On all-intra input (record.h265) this SDK produces different pixels
    // after a channel restart even with identical VPS/SPS/PPS. Keep one
    // continuous history for both batch decoding and frame-accurate seeks.
    static const std::vector<size_t> continuous{0};
    return backend == Backend::HiSi && sequence_.codec == Codec::HEVC && groups_.size() == size()
        ? continuous : groups_;
}

size_t Stream::restart(size_t frame, Backend backend) const {
    const auto &positions = groups(backend);
    return *std::prev(std::upper_bound(positions.begin(), positions.end(), frame));
}
} // namespace hevc
