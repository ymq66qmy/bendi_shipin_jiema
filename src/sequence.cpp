#include "sequence.h"

#include <algorithm>
#include <stdexcept>

namespace hevc {
namespace {
class Bits {
    std::vector<uint8_t> rbsp;
    size_t bit = 0;
public:
    Bits(const uint8_t *data, size_t size) {
        unsigned zeros = 0;
        for (size_t i = 0; i < size; ++i) {
            if (zeros == 2 && data[i] == 3) {
                zeros = 0;
                continue;
            }
            rbsp.push_back(data[i]);
            zeros = data[i] ? 0 : zeros + 1;
        }
    }

    void skip(size_t n) {
        if (n > rbsp.size() * 8 - bit) throw std::runtime_error("Truncated HEVC parameter set");
        bit += n;
    }

    unsigned get(unsigned n = 1) {
        size_t i = bit;
        skip(n);
        unsigned value = 0;
        for (; i < bit; ++i) value = value * 2 + ((rbsp[i / 8] >> (7 - i % 8)) & 1u);
        return value;
    }

    unsigned ue(unsigned limit = 0x7fffffff) {
        unsigned n = 0;
        while (!get()) if (++n > 30) throw std::runtime_error("Invalid HEVC code");
        const unsigned v = (1u << n) - 1 + get(n);
        if (v > limit) throw std::runtime_error("Unsupported HEVC parameter");
        return v;
    }
};

void profileTierLevel(Bits &b, unsigned layers) {
    b.skip(96);
    if (!layers) return;
    unsigned flags[8]{};
    for (unsigned i = 0; i < layers; ++i) flags[i] = b.get(2);
    b.skip((8 - layers) * 2);
    for (unsigned i = 0; i < layers; ++i) {
        if (flags[i] & 2) b.skip(88);
        if (flags[i] & 1) b.skip(8);
    }
}

unsigned ordering(Bits &b, unsigned layers) {
    unsigned refs = 0;
    for (unsigned i = b.get() ? 0 : layers; i <= layers; ++i) {
        refs = std::max(refs, b.ue(15));
        b.ue();
        b.ue();
    }
    return refs;
}

void scalingLists(Bits &b) {
    for (int size = 0; size < 4; ++size) {
        for (int id = 0; id < 6; id += size == 3 ? 3 : 1) {
            if (!b.get()) {
                b.ue();
                continue;
            }
            if (size > 1) b.ue();
            for (int i = 0; i < (size ? 64 : 16); ++i) b.ue();
        }
    }
}

void referenceSets(Bits &b) {
    unsigned previous = 0;
    const unsigned count = b.ue(64);
    for (unsigned i = 0; i < count; ++i) {
        if (i && b.get()) {
            b.skip(1);
            b.ue();
            unsigned used = 0;
            for (unsigned j = 0; j <= previous; ++j)
                if (b.get() || b.get()) ++used;
            previous = used;
        } else {
            const auto negative = b.ue(16);
            previous = negative + b.ue(16);
            for (unsigned j = 0; j < previous; ++j) {
                b.ue();
                b.skip(1);
            }
        }
    }
}

double timing(Bits &b) {
    if (!b.get()) return 0;
    const auto units = b.get(32);
    const auto scale = b.get(32);
    const auto ticks = b.get() ? b.ue() + 1 : 1;
    const double fps = units ? scale / (double(units) * ticks) : 0;
    return fps <= 1000 ? fps : 0;
}
} // namespace

double vpsRate(const uint8_t *payload, size_t size) {
    Bits b(payload, size);
    b.skip(12);
    const auto layers = b.get(3);
    b.skip(17);
    profileTierLevel(b, layers);
    ordering(b, layers);
    const auto lastLayer = b.get(6);
    const auto sets = b.ue(1023);
    b.skip(sets * (lastLayer + 1));
    return timing(b);
}

Sequence parseSps(const uint8_t *payload, size_t size) {
    Bits b(payload, size);
    Sequence s;
    b.skip(4);
    const unsigned layers = b.get(3);
    b.skip(1);
    profileTierLevel(b, layers);
    b.ue(15);
    if (b.ue(3) != 1) throw std::runtime_error("Expected YUV 4:2:0");
    s.width = b.ue(16384);
    s.height = b.ue(16384);
    if (s.width < 8 || s.height < 8) throw std::runtime_error("Invalid dimensions");
    if (b.get()) for (int i = 0; i < 4; ++i) b.ue(); // conformance window
    s.depth = 8 + b.ue(2);
    if (s.depth != 8 + b.ue(2) || s.depth == 9) throw std::runtime_error("Expected 8 or 10 bit");
    const unsigned pocBits = 4 + b.ue(12);
    s.references = ordering(b, layers);
    for (int i = 0; i < 6; ++i) b.ue();
    if (b.get() && b.get()) scalingLists(b);
    b.skip(2);
    if (b.get()) { // PCM
        b.skip(8);
        b.ue();
        b.ue();
        b.skip(1);
    }
    referenceSets(b);
    if (b.get()) b.skip(b.ue(32) * (pocBits + 1));
    b.skip(2);
    if (!b.get()) return s; // no VUI
    if (b.get() && b.get(8) == 255) b.skip(32);
    if (b.get()) b.skip(1);
    if (b.get()) {
        b.skip(3);
        s.fullRange = b.get() != 0;
        if (b.get()) {
            b.skip(16);
            s.matrix = b.get(8);
        }
    }
    if (b.get()) {
        b.ue();
        b.ue();
    }
    b.skip(3);
    if (b.get()) for (int i = 0; i < 4; ++i) b.ue();
    s.fps = timing(b);
    return s;
}
} // namespace hevc
