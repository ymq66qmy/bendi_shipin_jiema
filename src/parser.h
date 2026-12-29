#pragma once
#include "video_frame.h"
#include <functional>
#include <memory>

namespace net {
using Time = std::chrono::steady_clock::time_point;
struct Peer {
    uint32_t ip;
    uint16_t port;
};

class FrameEvents {
public:
    virtual ~FrameEvents() = default;
    virtual void listening(uint16_t port) = 0;
    virtual void rebinding() = 0;
    virtual void begin() = 0;
    virtual void finish(bool interrupted) = 0;
    virtual void stalled() = 0;
    virtual void loss(size_t lost, size_t invalid) = 0;
    virtual void enqueue(video::EncodedFrame frame) = 0;
};

// The stream parser chooses how many bytes to read directly into its final
// destination. Idle is only returned between records, never on a partial read.
enum class Read { Data, Idle, Closed };
using ReadBytes = std::function<Read(uint8_t *dst, size_t bytes, bool allowIdle)>;

class ProtocolParser {
public:
    virtual ~ProtocolParser() = default;
    // One call per TCP connection. True only on a valid end of stream.
    virtual bool stream(const ReadBytes &read) = 0;
    // Datagram bytes are borrowed only until this call returns.
    virtual void datagram(Peer peer, const uint8_t *data, size_t size, Time now) = 0;
    virtual void tick(Time now) = 0;
    // Flush pending datagrams when a finite capture ends without an end packet.
    virtual void endOfInput() {}
};
using ProtocolFactory = std::function<std::unique_ptr<ProtocolParser>(FrameEvents &)>;
// Defined by the protocol module chosen at link time. Callers may override it per listener.
std::unique_ptr<ProtocolParser> defaultProtocol(FrameEvents &output);
} // namespace net
