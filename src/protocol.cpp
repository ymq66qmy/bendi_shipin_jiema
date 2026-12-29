#include "protocol.h"
#include <algorithm>
#include <array>
#include <cstring>

namespace net {
namespace {
uint32_t read32(const uint8_t *p) {
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

size_t payload(Header h, bool udp) {
    return udp ? std::min<size_t>(fragmentSize, h.bytes - h.offset) : h.bytes;
}
} // namespace

// IEEE CRC-32 covers the entire compressed access unit before fragmentation.
uint32_t checksum(const uint8_t *data, size_t size) {
    static const auto table = [] {
        std::array<uint32_t, 256> values{};
        for (unsigned i = 0; i < values.size(); ++i) {
            uint32_t v = i;
            for (int j = 0; j < 8; ++j) v = (v >> 1) ^ ((v & 1) ? 0xedb88320u : 0u);
            values[i] = v;
        }
        return values;
    }();
    uint32_t crc = UINT32_MAX;
    for (size_t i = 0; i < size; ++i) crc = table[(crc ^ data[i]) & 255] ^ (crc >> 8);
    return ~crc;
}

std::vector<uint8_t> record(Header h, const uint8_t *frame, bool udp) {
    const auto count = payload(h, udp);
    std::vector<uint8_t> packet(h.size() + count + tailSize);
    std::memcpy(packet.data(), h.session ? "HVS2" : "HVS1", 4);
    size_t i = 4;
    for (uint32_t v : {h.number, h.bytes, h.offset, h.flags, h.session, h.periodUs, h.crc}) {
        if (i == h.size()) break;
        for (int shift : {24, 16, 8, 0}) packet[i++] = uint8_t(v >> shift);
    }
    if (count) std::memcpy(packet.data() + h.size(), frame + h.offset, count);
    std::memcpy(packet.data() + h.size() + count, "END!", tailSize);
    return packet;
}

std::optional<Header> parseHeader(const uint8_t *p, size_t size, bool udp) {
    if (size < headerSize || std::memcmp(p, "HVS", 3)) return {};
    Header h{read32(p + 4), read32(p + 8), read32(p + 12), read32(p + 16)};
    if (p[3] == '2') {
        if (size < extendedSize) return {};
        h.session = read32(p + 20);
        h.periodUs = read32(p + 24);
        h.crc = read32(p + 28);
        if (!h.session) return {};
    } else if (p[3] != '1') return {};
    if (h.flags == End) {
        if (h.bytes || h.offset || h.crc) return {};
    } else if (h.flags > Independent || h.number == UINT32_MAX || !h.bytes || h.bytes > maxFrame ||
               h.offset >= h.bytes || (udp ? h.offset % fragmentSize : h.offset)) return {};
    if (udp && (size != h.size() + payload(h, true) + tailSize || !validTail(p + size - tailSize)))
        return {};
    return h;
}

bool validTail(const uint8_t *tail) { return !std::memcmp(tail, "END!", tailSize); }

// Retire holes older than the reorder window, then emit contiguous complete
// frames. Skip entire gaps at once, even for a large frame number jump.
void Reassembler::advance(uint32_t cutoff) {
    while (!pending_.empty()) {
        auto first = pending_.begin();
        if (first->first > next_) {
            if (next_ >= cutoff) break;
            const auto limit = std::min(first->first, cutoff);
            lost += limit - next_;
            next_ = limit;
            continue;
        }
        auto &part = first->second;
        if (part.received == part.unit.data.size()) deliver_(std::move(part.unit));
        else if (next_ < cutoff) ++lost;
        else break;
        pending_.erase(first);
        ++next_;
    }
    if (next_ < cutoff) {
        lost += cutoff - next_;
        next_ = cutoff;
    }
}

bool Reassembler::accept(const uint8_t *p, size_t size, Clock::time_point now) {
    fresh = false;
    const auto h = parseHeader(p, size, true);
    if (!h) return false;
    if (h->flags == End) {
        if ((end_ && h->number != *end_) || h->number < next_ ||
            (!pending_.empty() && pending_.rbegin()->first >= h->number)) return false;
        fresh = !end_;
        end_ = h->number;
        return true;
    }
    if (end_ && h->number >= *end_) return false;
    if (h->number < next_) return true;
    constexpr uint32_t window = 8;
    // Joining an ongoing source does not imply losing its entire history.
    if (!next_ && pending_.empty() && h->number >= window) next_ = h->number;
    if (h->number - next_ >= window) advance(h->number - window + 1);
    auto &part = pending_[h->number];
    if (part.present.empty()) {
        part.unit = {h->number, h->flags == Independent, std::vector<uint8_t>(h->bytes)};
        part.unit.periodUs = h->periodUs;
        part.crc = h->crc;
        part.present.resize((h->bytes + fragmentSize - 1) / fragmentSize);
    } else if (part.unit.data.size() != h->bytes || part.unit.independent != (h->flags == Independent) ||
               part.crc != h->crc || part.unit.periodUs != h->periodUs) {
        return false;
    }
    const auto index = h->offset / fragmentSize;
    if (!part.present[index]) {
        const size_t bytes = payload(*h, true);
        fresh = true;
        // A large IDR may take much longer than the reorder timeout to
        // arrive. Only new bytes extend its lifetime, never duplicates.
        part.unit.arrived = now;
        std::memcpy(part.unit.data.data() + h->offset, p + h->size(), bytes);
        part.present[index] = true;
        part.received += bytes;
        if (part.received == h->bytes) {
            if (h->session && checksum(part.unit.data.data(), h->bytes) != h->crc) {
                ++corrupt;
                // Leave a hole. A complete retransmission can still fill it.
                part.received = 0;
                std::fill(part.present.begin(), part.present.end(), false);
            } else advance(next_);
        }
    }
    return true;
}

void Reassembler::expire(Clock::time_point now) {
    // Also retire missing/partial frames on a quiet or low frame-rate stream.
    // A later complete frame can expose a missing earlier frame.
    uint32_t cutoff = next_;
    for (const auto &[number, part] : pending_) {
        if (now - part.unit.arrived >= std::chrono::milliseconds(150))
            cutoff = std::max(cutoff, number + 1);
    }
    if (cutoff != next_) advance(cutoff);
}

void Reassembler::finish() {
    if (end_) advance(*end_);
    else if (!pending_.empty()) advance(pending_.rbegin()->first + 1);
}
} // namespace net
