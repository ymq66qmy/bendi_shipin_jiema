#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>

// Container and low-overhead OBU boundaries only. No decoder or transport dependencies.
namespace av1 {
inline bool ivf(const uint8_t *data, size_t size) {
    return size >= 4 && !std::memcmp(data, "DKIF", 4);
}

inline bool startsObu(const uint8_t *data, size_t size) {
    // Sized sequence header or temporal delimiter, with optional extension.
    return size >= 2 && ((data[0] & 0xfb) == 0x0a || (data[0] & 0xfb) == 0x12);
}

namespace detail {
inline uint32_t le32(const uint8_t *p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

struct Obu {
    unsigned type;
    const uint8_t *payload;
    size_t size;
};

inline Obu read(const uint8_t *data, size_t end, size_t &pos) {
    const auto header = data[pos++];
    if ((header & 0x83) != 2) throw std::runtime_error("Expected AV1 OBU with size field");
    const unsigned type = (header >> 3) & 15;
    if (header & 4) {
        if (pos == end || (data[pos] & 31)) throw std::runtime_error("Unsupported AV1 spatial layer");
        ++pos;
    }
    uint64_t length = 0;
    for (unsigned i = 0; i < 8 && pos < end; ++i) {
        const auto b = data[pos++];
        length |= uint64_t(b & 127) << (7 * i);
        if (b & 128) continue;
        if (length > end - pos || (type == 2 && length) ||
            (!length && (type == 1 || type == 3 || type == 4 || type == 6)))
            throw std::runtime_error("Invalid AV1 OBU length");
        const auto *payload = data + pos;
        pos += size_t(length);
        return {type, payload, size_t(length)};
    }
    throw std::runtime_error("Truncated AV1 OBU size");
}

// One temporal unit can contain hidden reference pictures before the displayed
// picture. show_existing_frame counts as output but never starts a new group.
struct Picture {
    bool sequence = false, reduced = false, coded = false, shown = false, key = false;
    bool needsTiles = false, filmGrain = false;
    void add(Obu obu) {
        if (obu.type == 1) {
            if (coded) throw std::runtime_error("Unexpected AV1 sequence header");
            sequence = true;
            // film_grain_params_present is the final bit of sequence_header_obu,
            // immediately before the trailing one bit and zero padding.
            size_t n = obu.size;
            while (n && !obu.payload[n - 1]) --n;
            if (!n) throw std::runtime_error("Empty AV1 sequence header");
            unsigned tail = obu.payload[n - 1];
            if (n > 1) tail |= unsigned(obu.payload[n - 2]) << 8;
            while (!(tail & 1)) tail >>= 1;
            filmGrain = (tail & 2) != 0;
            reduced = (obu.payload[0] & 8) != 0;
        } else if (obu.type == 3 || obu.type == 6) {
            if (shown || needsTiles) throw std::runtime_error("Invalid AV1 picture boundary");
            const uint8_t bits = obu.payload[0];
            const bool existing = !reduced && (bits & 128);
            shown = reduced || existing || (bits & 16);
            key = sequence && !coded && (reduced || (shown && !existing && !(bits & 96)));
            coded = true;
            needsTiles = obu.type == 3 && !existing;
        } else if (obu.type == 4) {
            if (!coded) throw std::runtime_error("AV1 tiles without a picture");
            needsTiles = false;
        }
    }
    void validate() const {
        if (!shown || needsTiles) throw std::runtime_error("Incomplete AV1 temporal unit");
    }
};
} // namespace detail

inline bool hasSequenceHeader(const uint8_t *data, size_t size) {
    size_t pos = 0;
    while (pos < size) {
        const auto obu = detail::read(data, size, pos);
        if (obu.type == 1) return true;
        if (obu.type != 2 && obu.type != 5 && obu.type != 15) break;
    }
    return false;
}

// Emit (offset, length, independently decodable, film grain). The callback may compact
// completed IVF payloads towards the front of the buffer, never unread bytes.
template<class Emit>
double index(const uint8_t *data, size_t size, Emit emit) {
    using namespace detail;
    size_t pos = 0;
    if (ivf(data, size)) {
        if (size < 32 || data[4] || data[5] || std::memcmp(data + 8, "AV01", 4))
            throw std::runtime_error("Expected AV1 IVF (AV01)");
        pos = data[6] + 256u * data[7];
        if (pos < 32 || pos >= size) throw std::runtime_error("Invalid IVF file header");
        const auto rate = le32(data + 16), scale = le32(data + 20);
        while (pos < size) {
            if (size - pos < 12) throw std::runtime_error("Truncated IVF record");
            const size_t count = le32(data + pos);
            pos += 12;
            if (!count || count > size - pos) throw std::runtime_error("Invalid IVF frame length");
            const auto begin = pos, end = pos + count;
            Picture pic;
            while (pos < end) pic.add(read(data, end, pos));
            pic.validate();
            if (!emit(begin, count, pic.key, pic.filmGrain)) return 0;
        }
        return scale && rate && double(rate) / scale <= 1000 ? double(rate) / scale : 0;
    }
    Picture pic;
    size_t begin = 0;
    while (pos < size) {
        const auto offset = pos;
        const auto obu = read(data, size, pos);
        const bool delimiter = obu.type == 2;
        const bool newPicture = pic.shown && (obu.type == 1 || obu.type == 3 || obu.type == 6);
        if ((delimiter && offset != begin) || newPicture) {
            pic.validate();
            if (!emit(begin, offset - begin, pic.key, pic.filmGrain)) return 0;
            begin = offset;
            pic = {};
        }
        pic.add(obu);
    }
    pic.validate();
    emit(begin, size - begin, pic.key, pic.filmGrain);
    return 0;
}
} // namespace av1
