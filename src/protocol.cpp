#include "protocol.h"
#include <algorithm>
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

std::vector<uint8_t> record(Header h, const uint8_t *frame, bool udp) {
    const auto count = payload(h, udp);
    std::vector<uint8_t> packet(headerSize + count + tailSize);
    std::memcpy(packet.data(), "HVS1", 4);
    size_t i = 4;
    for (uint32_t v : {h.number, h.bytes, h.offset, h.flags})
        for (int shift : {24, 16, 8, 0}) packet[i++] = uint8_t(v >> shift);
    if (count) std::memcpy(packet.data() + headerSize, frame + h.offset, count);
    std::memcpy(packet.data() + headerSize + count, "END!", tailSize);
    return packet;
}

std::optional<Header> parseHeader(const uint8_t *p, bool udp) {
    if (std::memcmp(p, "HVS1", 4)) return {};
    Header h{read32(p + 4), read32(p + 8), read32(p + 12), read32(p + 16)};
    if (h.flags == End) {
        if (h.bytes || h.offset) return {};
    } else if (h.flags > Independent || h.number == UINT32_MAX || !h.bytes || h.bytes > maxFrame ||
               h.offset >= h.bytes || (udp ? h.offset % fragmentSize : h.offset)) return {};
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

bool Reassembler::accept(const uint8_t *p, size_t size) {
    if (size < headerSize + tailSize || !validTail(p + size - tailSize)) return false;
    const auto h = parseHeader(p, true);
    if (!h || size != headerSize + payload(*h, true) + tailSize) return false;
    if (h->flags == End) {
        if ((end_ && h->number != *end_) || h->number < next_ ||
            (!pending_.empty() && pending_.rbegin()->first >= h->number)) return false;
        end_ = h->number;
        return true;
    }
    if (end_ && h->number >= *end_) return false;
    if (h->number < next_) return true;
    constexpr uint32_t window = 8;
    if (h->number - next_ >= window) advance(h->number - window + 1);
    auto &part = pending_[h->number];
    if (part.present.empty()) {
        part.unit = {h->number, h->flags == Independent, std::vector<uint8_t>(h->bytes)};
        part.present.resize((h->bytes + fragmentSize - 1) / fragmentSize);
    } else if (part.unit.data.size() != h->bytes || part.unit.independent != (h->flags == Independent)) {
        return false;
    }
    const auto index = h->offset / fragmentSize;
    if (!part.present[index]) {
        const size_t bytes = payload(*h, true);
        std::memcpy(part.unit.data.data() + h->offset, p + headerSize, bytes);
        part.present[index] = true;
        part.received += bytes;
        if (part.received == h->bytes) advance(next_);
    }
    return true;
}

void Reassembler::finish() {
    if (end_) advance(*end_);
    else if (!pending_.empty()) advance(pending_.rbegin()->first + 1);
}
} // namespace net
