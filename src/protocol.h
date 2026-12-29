#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <vector>

namespace net {

// HVS1 carries one Annex B access unit per frame. TCP uses one record,
// UDP uses fixed-size fragments (apart from the last fragment).
constexpr size_t headerSize = 20, tailSize = 4, fragmentSize = 1400;
constexpr uint32_t maxFrame = 8u << 20;
enum Flag : uint32_t { Independent = 1, End = 2 };

struct Header {
    uint32_t number, bytes, offset, flags;
};

struct Unit {
    uint32_t number;
    bool independent;
    std::vector<uint8_t> data;
};

std::vector<uint8_t> record(Header header, const uint8_t *frame, bool udp);
std::optional<Header> parseHeader(const uint8_t *data, bool udp);
bool validTail(const uint8_t *tail);

class Reassembler {
    struct Partial {
        Unit unit;
        std::vector<bool> present;
        size_t received = 0;
    };
    std::map<uint32_t, Partial> pending_;
    uint32_t next_ = 0;
    std::optional<uint32_t> end_;
    std::function<void(Unit)> deliver_;
    void advance(uint32_t cutoff);

public:
    explicit Reassembler(std::function<void(Unit)> deliver) : deliver_(std::move(deliver)) {}
    bool accept(const uint8_t *packet, size_t size);
    bool ending() const { return end_.has_value(); }
    bool complete() const { return end_ && next_ == *end_; }
    void finish();
    size_t lost = 0;
};
} // namespace net
