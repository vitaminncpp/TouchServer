#pragma once

#include <touchdroid/protocol.hpp>
#include <optional>

namespace touchdroid::transport {
// One connected peer. Ownership and all calls stay on its I/O executor.
class Peer {
public:
    virtual ~Peer() = default;
    virtual bool send(protocol::Envelope message) = 0;
    // Nonblocking. An empty result means no complete envelope is available.
    virtual std::optional<protocol::Envelope> try_receive() = 0;
    virtual void close() noexcept = 0;
};
} // namespace touchdroid::transport
