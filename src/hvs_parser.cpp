#include "parser.h"
#include "protocol.h"
#include <algorithm>
#include <deque>

namespace net {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

auto stallThreshold(uint32_t periodUs) {
    return std::max(500ms, std::chrono::milliseconds(std::min(periodUs, 100000000u) / 500));
}

class HvsParser final : public ProtocolParser {
    FrameEvents &output;
    struct Source {
        uint32_t ip, session;
        uint16_t port;
        bool operator==(const Source &b) const {
            return ip == b.ip && port == b.port && session == b.session;
        }
    };
    std::optional<Source> peer, timedOut;
    std::deque<Source> retired;
    std::optional<Reassembler> assembler;
    Time last{}, deadline = Time::max();
    std::chrono::milliseconds threshold = stallThreshold(0);
    size_t lost = 0, corrupt = 0;

    void publishLoss() {
        if (lost == assembler->lost && corrupt == assembler->corrupt) return;
        output.loss(assembler->lost - lost, assembler->corrupt - corrupt);
        lost = assembler->lost;
        corrupt = assembler->corrupt;
    }
    void retire(Source source) {
        if (!source.session) return;
        retired.push_back(source);
        if (retired.size() > 16) retired.pop_front();
    }
    void closeSource(bool interrupted, bool superseded) {
        assembler->finish();
        publishLoss();
        if (superseded) retire(*peer);
        else timedOut = peer;
        peer.reset();
        assembler.reset();
        output.finish(interrupted);
    }
public:
    explicit HvsParser(FrameEvents &sink) : output(sink) {}

    void endOfInput() override {
        if (peer) closeSource(!assembler->ending(), false);
    }

    bool stream(const ReadBytes &read) override {
        std::optional<uint32_t> session, expected;
        auto activity = Clock::now();
        auto timeout = stallThreshold(0);
        uint8_t header[extendedSize], tail[tailSize];
        for (;;) {
            const auto rc = read(header, headerSize, true);
            if (rc == Read::Closed) return false;
            if (rc == Read::Idle) {
                if (Clock::now() - activity > timeout) output.stalled();
                continue;
            }
            const bool extended = header[3] == '2';
            if (extended && read(header + headerSize, extendedSize - headerSize, false) != Read::Data)
                return false;
            const auto h = parseHeader(header, extended ? extendedSize : headerSize, false);
            if (!h || (session && h->session != *session)) {
                output.loss(0, 1);
                return false; // no trustworthy length: discard this connection only
            }
            session = h->session;
            timeout = stallThreshold(h->periodUs);
            Unit unit{h->number, h->flags == Independent, std::vector<uint8_t>(h->bytes), h->periodUs};
            if (read(unit.data.data(), h->bytes, false) != Read::Data ||
                read(tail, sizeof tail, false) != Read::Data) return false;
            activity = Clock::now();
            const bool valid = validTail(tail) && (!h->session || checksum(unit.data.data(), h->bytes) == h->crc);
            const size_t gap = expected && h->number > *expected ? h->number - *expected : 0;
            if (gap || !valid) output.loss(gap + (!valid && h->flags != End), !valid);
            if (h->flags == End) return valid;
            expected = h->number + 1;
            if (valid) output.enqueue(std::move(unit));
        }
    }

    void tick(Time now) override {
        if (!peer) return;
        assembler->expire(now);
        publishLoss();
        if (assembler->complete() || now >= deadline) closeSource(false, true);
        else if (now - last >= std::max(5000ms, threshold * 2)) closeSource(true, false);
        else if (now - last >= threshold) output.stalled();
    }

    void datagram(Peer from, const uint8_t *packet, size_t n, Time now) override {
        const auto h = parseHeader(packet, n, true);
        if (!h) return output.loss(0, 1);
        const Source source{from.ip, h->session, from.port};
        if (std::find(retired.begin(), retired.end(), source) != retired.end()) return;
        const bool restart = !h->session && peer && *peer == source && !h->number &&
            h->flags == Independent && assembler->next() && (now - last > 500ms || assembler->next() >= 8);
        if (peer && (restart || !(*peer == source))) {
            // Ignore unrelated hosts until idle. A new session on this host
            // may take over immediately, even halfway through a fragmented frame.
            if (h->flags == End || (now - last < 500ms &&
                (peer->ip != source.ip || (!h->session && h->flags != Independent)))) return;
            closeSource(true, true);
        }
        if (!peer) {
            if (h->flags == End) return;
            if (timedOut && !(*timedOut == source)) retire(*timedOut);
            timedOut.reset();
            peer = source;
            output.begin();
            assembler.emplace([this](Unit frame) { output.enqueue(std::move(frame)); });
            last = now;
            deadline = Time::max();
            lost = corrupt = 0;
        }
        if (!assembler->accept(packet, n, now)) return output.loss(0, 1);
        if (assembler->fresh) {
            last = now;
            threshold = stallThreshold(h->periodUs);
        }
        if (assembler->ending() && deadline == Time::max()) deadline = last + 150ms;
        publishLoss();
    }
};
} // namespace

std::unique_ptr<ProtocolParser> defaultProtocol(FrameEvents &output) {
    return std::make_unique<HvsParser>(output);
}
} // namespace net
