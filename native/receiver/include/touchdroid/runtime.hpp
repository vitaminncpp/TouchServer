#pragma once

#include <touchdroid/peer.hpp>
#include <touchdroid/ports.hpp>
#include <memory>

namespace touchdroid::receiver {
// The desktop host owns these services and outlives every connection.
struct Services {
    Clock& clock;
    Identity& identity;
    TrustStore& trust;
};

// Each connection exclusively owns its peer, input ledger and clipboard work.
// Call on a single owner thread. No packet dispatch is enabled in Phase 01.
class Runtime final {
public:
    Runtime(Services services, std::unique_ptr<transport::Peer> peer,
            std::unique_ptr<Input> input, std::unique_ptr<Clipboard> clipboard);
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;
    ~Runtime();

    void stop() noexcept;
    bool stopped() const noexcept { return !peer_; }

private:
    Services services_;
    std::unique_ptr<transport::Peer> peer_;
    std::unique_ptr<Input> input_;
    std::unique_ptr<Clipboard> clipboard_;
};
} // namespace touchdroid::receiver
