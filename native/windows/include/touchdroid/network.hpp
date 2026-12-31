#pragma once

#include <touchdroid/pairing.hpp>
#include <touchdroid/profile.hpp>
#include <touchdroid/session.hpp>
#include <touchdroid/input_dispatcher.hpp>
#include <touchdroid/clipboard_worker.hpp>
#include <functional>
#include <memory>
#include <string>

namespace touchdroid::windows {
namespace network { struct Platform; struct ListenerTest; struct PairingTest; struct SessionTest; }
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

struct InputHealth {
    bool has_failure{};
    bool unresolved_release{};
    std::uint64_t close_code{};
};

// Optional session runtime configuration. Defaults keep implemented_features
// at 0 and no input sink factory so simulation and automated tests stay safe.
struct SessionConfig {
    std::uint32_t implemented_features{};
    bool initial_smoothing{};
    std::function<void(std::uint64_t generation, protocol::DeviceId const& peer_id,
                       std::uint32_t grants)> on_simulated_input;
    std::function<void(std::uint64_t generation)> on_release_owned;
    std::function<void(std::uint64_t generation)> on_cancel_clipboard;
    receiver::ClipboardFactory clipboard_backend_factory;
    std::shared_ptr<receiver::ClipboardWorker> clipboard_worker;
    std::function<std::unique_ptr<receiver::InputSink>(std::uint64_t)> input_sink_factory;
    std::function<void(bool unresolved_release, std::uint64_t close_code)> on_input_failure;
};

// A single worker owns network enumeration, UDP sockets, QUIC, pairing, sessions and DNS-SD.
// Notifications carry no peer or pairing material. Read the latest snapshot.
class Listener final {
public:
    Listener(std::shared_ptr<Profile> profile, std::function<void()> notify);
    Listener(std::shared_ptr<Profile> profile, std::function<void()> notify,
             SessionConfig config);
    ~Listener();
    Listener(Listener const&) = delete;
    Listener& operator=(Listener const&) = delete;
    void advertise(unsigned long long generation, int remaining_seconds, bool busy);
    bool open_pairing();
    void close_pairing();
    bool approve_pairing(std::uint64_t attempt_id, unsigned grants);
    void deny_pairing(std::uint64_t attempt_id);
    PairingView pairing_snapshot() const;
    receiver::SessionView session_snapshot() const;
    // Read a consistent set of values from a single publication.
    void snapshot_into(Link&, PairingView&, receiver::SessionView&, InputHealth&) const;
    // Signal cancellation now. Only the background owner joins the worker.
    void request_stop(std::uint64_t code);
    std::uint64_t request_block(Profile::Id const& pin, std::uint64_t code);
    void wait_for_command(std::uint64_t ticket);
    // Owner thread only. Wait for input cleanup before reading final health.
    // Resume creates a fresh listener.
    InputHealth stop_and_collect(std::uint64_t code);
    void stop_for_pause();
    void disconnect_session(std::uint64_t code = receiver::session::close_normal);
    void block_peer(Profile::Id const& pin, std::uint64_t code);
    void notify_peer_updated(Profile::Id const& pin, unsigned grants);
    void notify_peer_forgotten(Profile::Id const& pin);
    void set_smoothing(bool enabled);
    InputHealth input_health() const;
    void refresh();
    Link snapshot() const;
private:
    friend struct network::ListenerTest;
    friend struct network::PairingTest;
    friend struct network::SessionTest;
    Listener(std::shared_ptr<Profile>, std::function<void()>, std::shared_ptr<network::Platform>,
             SessionConfig config = {});
    struct Worker;
    std::unique_ptr<Worker> worker_;
};
} // namespace touchdroid::windows
