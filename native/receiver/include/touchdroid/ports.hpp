#pragma once

#include <touchdroid/protocol.hpp>
#include <chrono>
#include <optional>
#include <string>
#include <string_view>

namespace touchdroid::receiver {
struct Clock {
    virtual ~Clock() = default;
    virtual std::chrono::steady_clock::time_point now() const noexcept = 0;
};

// Private keys stay in the platform provider.
struct Identity {
    virtual ~Identity() = default;
    virtual protocol::DeviceId device_id() const = 0;
};

struct PeerRecord {
    std::string label;
    std::uint32_t grants;
};

struct TrustStore {
    virtual ~TrustStore() = default;
    virtual std::optional<PeerRecord> find(const protocol::DeviceId& id) const = 0;
    virtual bool save(const protocol::DeviceId& id, const PeerRecord& record) = 0;
    virtual bool forget(const protocol::DeviceId& id) = 0;
};

struct Input {
    virtual ~Input() = default;
    virtual bool move(protocol::PointerDelta delta) = 0;
    virtual void release_owned() noexcept = 0;
};

struct Clipboard {
    virtual ~Clipboard() = default;
    virtual std::optional<std::string> read_text() = 0;
    virtual bool write_text(std::string_view text) = 0;
    virtual void cancel() noexcept = 0;
};
} // namespace touchdroid::receiver
