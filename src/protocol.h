#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <vector>

namespace net {

// HVS1 and HVS2 carry one Annex B access unit per frame. TCP uses one record,
// UDP uses fixed-size fragments (apart from the last fragment).
constexpr size_t headerSize = 20, extendedSize = 32, tailSize = 4, fragmentSize = 1400;
constexpr uint32_t maxFrame = 8u << 20;
enum Flag : uint32_t { Independent = 1, End = 2 };

struct Header {
    uint32_t number, bytes, offset, flags;
    uint32_t session = 0, periodUs = 0, crc = 0;
    size_t size() const { return session ? extendedSize : headerSize; }
};

struct Unit {
    uint32_t number;
    bool independent;
    std::vector<uint8_t> data;
    uint32_t periodUs = 0;
    uint64_t connection = 0; // local generation, independent of sender's sequence numbers
    std::chrono::steady_clock::time_point arrived{};
};

uint32_t checksum(const uint8_t *data, size_t size);
std::vector<uint8_t> record(Header header, const uint8_t *frame, bool udp);
std::optional<Header> parseHeader(const uint8_t *data, size_t size, bool udp);
bool validTail(const uint8_t *tail);

class Reassembler {
    using Clock = std::chrono::steady_clock;
    struct Partial {
        Unit unit;
        std::vector<bool> present;
        size_t received = 0;
        uint32_t crc = 0;
    };
    std::map<uint32_t, Partial> pending_;
    uint32_t next_ = 0;
    std::optional<uint32_t> end_;
    std::function<void(Unit)> deliver_;
    void advance(uint32_t cutoff);

public:
    explicit Reassembler(std::function<void(Unit)> deliver) : deliver_(std::move(deliver)) {}
    bool accept(const uint8_t *packet, size_t size, Clock::time_point now = Clock::now());
    void expire(Clock::time_point now);
    bool ending() const { return end_.has_value(); }
    bool complete() const { return end_ && next_ == *end_; }
    void finish();
    uint32_t next() const { return next_; }
    bool fresh = false;
    size_t lost = 0, corrupt = 0;
};
} // namespace net
