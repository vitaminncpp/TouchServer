#pragma once

#include <touchdroid/pairing.hpp>
#include <touchdroid/profile.hpp>
#include <functional>
#include <memory>
#include <string>

namespace touchdroid::windows {
namespace network { struct Platform; struct ListenerTest; struct PairingTest; }
enum class LinkState { searching, no_private_network, port_in_use, failed, listening };
enum class Firewall { unknown, blocked, verified };
enum class Publication { off, pending, published, failed };

struct Link {
    LinkState state{LinkState::searching};
    Firewall firewall{Firewall::unknown};
    Publication discovery{Publication::off};
    std::wstring name, ipv4, ipv6;
    unsigned port{};
    unsigned long long generation{};

    std::wstring const& address(bool prefer6 = false) const noexcept {
        return ipv4.empty() || (prefer6 && !ipv6.empty()) ? ipv6 : ipv4;
    }
};

// A single worker owns network enumeration, UDP sockets, QUIC, pairing and DNS-SD.
// Notifications carry no peer or pairing material. Read the latest snapshot.
class Listener final {
public:
    Listener(std::shared_ptr<Profile> profile, std::function<void()> notify);
    ~Listener();
    Listener(Listener const&) = delete;
    Listener& operator=(Listener const&) = delete;
    void advertise(unsigned long long generation, int remaining_seconds, bool busy);
    bool open_pairing();
    void close_pairing();
    bool approve_pairing(std::uint64_t attempt_id, unsigned grants);
    void deny_pairing(std::uint64_t attempt_id);
    PairingView pairing_snapshot() const;
    void refresh();
    Link snapshot() const;
private:
    friend struct network::ListenerTest;
    friend struct network::PairingTest;
    Listener(std::shared_ptr<Profile>, std::function<void()>, std::shared_ptr<network::Platform>);
    struct Worker;
    std::unique_ptr<Worker> worker_;
};
} // namespace touchdroid::windows
