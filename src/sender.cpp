#include "sender.h"
#include "protocol.h"
#include "socket_support.h"
#include <algorithm>
#include <random>
#include <thread>

namespace net {
using namespace detail;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

void sendStream(const Endpoint &to, const hevc::Stream &stream, double fps, size_t frames,
                bool legacy, unsigned retries) {
    if (!stream.repeatable()) throw std::runtime_error("Input must start with an independent frame with sequence headers");
    if (!frames || frames > stream.size() || frames > UINT32_MAX || !(fps == 0 || (fps >= 0.01 && fps <= 1000)))
        throw std::runtime_error("Invalid frame count or fps");
    Winsock winsock;
    const auto addr = address(to);
    const auto &keys = stream.groups(hevc::Backend::FFmpeg);
    const auto period = !legacy && fps ? uint32_t(1000000 / fps + 0.5) : 0u;
    size_t i = 0;
    unsigned attempts = 0;
    for (;;) {
        Socket peer(socket(AF_INET, to.udp ? SOCK_DGRAM : SOCK_STREAM, 0));
        const DWORD timeout = 5000;
        if (setsockopt(peer.handle, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&timeout), sizeof timeout))
            fail("SO_SNDTIMEO failed");
        auto write = [&](const std::vector<uint8_t> &packet) {
            size_t pos = 0;
            while (pos < packet.size()) {
                const int n = send(peer.handle, reinterpret_cast<const char *>(packet.data() + pos),
                                   int(packet.size() - pos), 0);
                if (n <= 0 || (to.udp && size_t(n) != packet.size())) return false;
                pos += n;
            }
            return true;
        };
        if (!connect(peer.handle, reinterpret_cast<const sockaddr *>(&addr), sizeof addr)) {
            const uint32_t id = legacy ? 0u : std::max(1u, uint32_t(std::random_device{}()));
            auto next = Clock::now();
            for (; i < frames; ++i) {
                if (fps) {
                    std::this_thread::sleep_until(next);
                    next = std::max(next, Clock::now() - 50ms) +
                        std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1 / fps));
                }
                if (stream.length(i) > maxFrame) throw std::runtime_error("Access unit exceeds 8 MiB");
                const auto key = std::binary_search(keys.begin(), keys.end(), i);
                Header h{uint32_t(i), uint32_t(stream.length(i)), 0, key ? Independent : 0u, id, period};
                if (id) h.crc = checksum(stream.data(i), h.bytes);
                while (h.offset < h.bytes && write(record(h, stream.data(i), to.udp)))
                    h.offset += to.udp ? uint32_t(fragmentSize) : h.bytes;
                if (h.offset < h.bytes) break;
            }
            if (i == frames) {
                const auto end = record({uint32_t(frames), 0, 0, End, id}, nullptr, to.udp);
                if (write(end)) {
                    if (to.udp) { write(end); write(end); }
                    else shutdown(peer.handle, SD_SEND);
                    return;
                }
            }
        }
        if (to.udp || attempts >= retries) fail("connect/send failed");
        i = stream.restart(std::min(i, frames - 1), hevc::Backend::FFmpeg);
        std::this_thread::sleep_for(std::chrono::milliseconds(250u << std::min(attempts, 3u)));
        ++attempts;
    }
}
} // namespace net
