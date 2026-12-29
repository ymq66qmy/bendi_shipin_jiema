#include "raw_file.h"
#include <algorithm>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <thread>

namespace net::raw {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

// VRAW v1, Windows x64 little endian. Preserve the network byte order of Peer.
// No video or application-protocol fields are interpreted by this file format.
struct Header {
    char magic[4] = {'V','R','A','W'};
    uint8_t version = 1, udp = 0, reserved[2]{};
};
struct Block {
    int64_t us;
    uint32_t length, ip;
    uint16_t port;
    Part part;
    uint8_t reserved[5]{};
};
static_assert(sizeof(Header) == 8 && sizeof(Block) == 24);
constexpr size_t maxBlock = 16u << 20;

void write(std::FILE *file, const void *data, size_t size) {
    if (size && std::fwrite(data, 1, size, file) != size) throw std::runtime_error("Capture write failed");
}

class Reader {
    std::ifstream input;
    const std::atomic_bool &stop;
    const Time start = Clock::now();
    Time due = start;
    Block block{};
    size_t remaining = 0;
    bool valid = false;

    void read(void *dst, size_t n) {
        if (n && !input.read(static_cast<char *>(dst), n)) throw std::runtime_error("Truncated VRAW file");
    }

public:
    bool udp;
    Reader(const std::filesystem::path &path, const std::atomic_bool &cancel)
        : input(path, std::ios::binary), stop(cancel) {
        if (!input) throw std::runtime_error("Cannot open VRAW file");
        Header h;
        read(&h, sizeof h);
        if (std::memcmp(h.magic, "VRAW", 4) || h.version != 1 || h.udp > 1)
            throw std::runtime_error("Invalid VRAW header");
        udp = h.udp != 0;
    }

    Part part() const { return block.part; }
    Time time() const { return start + std::chrono::microseconds(block.us); }
    bool next() {
        if (stop) return false;
        if (valid) return true;
        const auto previous = block.us;
        if (input.peek() == EOF && input.eof()) return false;
        read(&block, sizeof block);
        const auto kind = part();
        const bool data = kind == Part::TcpStart || kind == Part::TcpData;
        if (block.us < previous || block.us > 365LL * 86400 * 1000000 ||
            (kind != Part::Reset && (udp ? kind != Part::Datagram : !data && kind != Part::TcpEnd)) ||
            (data ? !block.length || block.length > maxBlock :
             kind == Part::Datagram ? block.length > 65535 : block.length != 0))
            throw std::runtime_error("Invalid VRAW record");
        // Bound dead air in the UI, but deliver original timestamps to the UDP parser.
        due += std::chrono::microseconds(std::min<int64_t>(block.us - previous, 5000000));
        remaining = block.length;
        valid = true;
        return true;
    }

    bool wait(bool allowIdle = false, ProtocolParser *timer = nullptr) const {
        while (!stop) {
            const auto now = Clock::now();
            if (now >= due) return true;
            std::this_thread::sleep_until(std::min(due, now + 50ms));
            const auto wake = Clock::now();
            if (wake < due) {
                if (allowIdle) return false;
                if (timer) timer->tick(time() - (due - wake));
            }
        }
        return false;
    }

    void skip() {
        if (remaining && input.ignore(remaining).gcount() != std::streamsize(remaining))
            throw std::runtime_error("Truncated VRAW record");
        valid = false;
    }

    Read bytes(uint8_t *dst, size_t size, bool idle) {
        while (size) {
            if (!next()) return Read::Closed;
            if (!wait(idle)) return stop ? Read::Closed : Read::Idle;
            if (part() == Part::TcpEnd || part() == Part::Reset) return Read::Closed;
            const size_t n = std::min(remaining, size);
            read(dst, n);
            dst += n;
            remaining -= n;
            size -= n;
            idle = false;
            if (!remaining) valid = false;
        }
        return Read::Data;
    }

    void packet(ProtocolParser &parser, std::vector<uint8_t> &buffer) {
        buffer.resize(remaining);
        read(buffer.data(), remaining);
        valid = false;
        parser.tick(time());
        parser.datagram({block.ip, block.port}, buffer.data(), buffer.size(), time());
    }
};
} // namespace

void begin(std::FILE *file, bool udp) {
    Header h;
    h.udp = udp;
    write(file, &h, sizeof h);
}

void append(std::FILE *file, WireEvent event, Time start, const std::vector<uint8_t> &bytes) {
    if (bytes.size() > maxBlock) throw std::runtime_error("Oversized capture block");
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(event.time - start).count();
    Block block{us, uint32_t(bytes.size()), event.peer.ip, event.peer.port, event.part};
    write(file, &block, sizeof block);
    write(file, bytes.data(), bytes.size());
}

void replay(const std::filesystem::path &path, const std::atomic_bool &stop,
            const ProtocolFactory &factory, FrameEvents &output) {
    Reader source(path, stop);
    auto create = [&] {
        auto parser = factory ? factory(output) : nullptr;
        if (!parser) throw std::runtime_error("Missing protocol parser");
        return parser;
    };
    auto parser = create();
    std::vector<uint8_t> packet;
    while (source.next() && source.wait(false, source.udp ? parser.get() : nullptr)) {
        if (source.part() == Part::Reset) {
            source.skip();
            output.rebinding();
            parser = create();
        } else if (source.udp) {
            source.packet(*parser, packet);
        } else if (source.part() == Part::TcpStart) {
            output.begin();
            const bool clean = parser->stream([&](uint8_t *dst, size_t n, bool idle) {
                return source.bytes(dst, n, idle);
            });
            if (stop) return;
            output.finish(!clean);
            // As with closing a live socket, discard unread bytes of this connection.
            while (source.next() && source.part() != Part::Reset) {
                const bool end = source.part() == Part::TcpEnd;
                source.skip();
                if (end) break;
            }
        } else {
            // Recording started inside a TCP record. Keep it on disk, join at the next boundary.
            source.skip();
        }
    }
    if (!stop) parser->endOfInput();
}
} // namespace net::raw
