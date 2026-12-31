#pragma once

#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <touchdroid/input_dispatcher.hpp>
#include <touchdroid/network.hpp>
#include <touchdroid/pairing.hpp>
#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace touchdroid::windows::network {
constexpr unsigned default_port = 5480;

inline bool accepts_clipboard_stream(bool active, std::uint32_t features, bool fin) {
    namespace s = receiver::session;
    return active && (features & (s::feature_clip_read | s::feature_clip_write)) && !fin;
}

struct Address {
    sockaddr_storage value{};
    unsigned prefix{};
    unsigned index{};
    int family() const { return value.ss_family; }
    int length() const { return family() == AF_INET ? sizeof(sockaddr_in) : sizeof(sockaddr_in6); }
    sockaddr* ptr() { return reinterpret_cast<sockaddr*>(&value); }
    std::wstring text() const;
    bool local(sockaddr_storage const& remote) const;
};

struct Adapter {
    std::wstring name, alias;
    GUID network{};
    bool private_only{}, up{};
    unsigned metric{};
    Address v4, v6;
    bool operator==(Adapter const& other) const;
};

std::vector<Adapter> enumerate();
Adapter select_private(std::vector<Adapter> adapters);
Firewall inspect_firewall(Adapter const& adapter, unsigned port);
struct Policy {
    bool enabled{}, block_all{}, exact_private_allow{}, possible_block{}, uncertain{};
    Firewall result() const noexcept;
};

struct Records {
    std::wstring instance, target, pair, state;
    unsigned port{};
};
Records records(std::wstring name, unsigned port, bool pairing, bool busy);

struct Announcement {
    virtual ~Announcement() = default;
    virtual Publication status() const = 0;
};
class Registration final : public Announcement {
    struct Operation;
    std::shared_ptr<Operation> op_;
public:
    Registration(Adapter const& adapter, Records const& records);
    ~Registration();
    Publication status() const override;
};

// Tests substitute adapter snapshots and the multicast provider. The UDP
// sockets, QUIC engine and lifetime transitions still run on the real worker.
struct Platform {
    virtual ~Platform() = default;
    virtual std::vector<Adapter> adapters() { return enumerate(); }
    virtual Firewall firewall(Adapter const& adapter, unsigned port) {
        return inspect_firewall(adapter, port);
    }
    virtual std::unique_ptr<Announcement> publish(Adapter const& adapter, Records const& data) {
        return std::make_unique<Registration>(adapter, data);
    }
};

class Socket {
    SOCKET fd_{INVALID_SOCKET};
    LPFN_WSARECVMSG receive_{};
public:
    Address local;
    int error{};
    Socket(Address address, unsigned port);
    ~Socket();
    Socket(Socket const&) = delete;
    Socket& operator=(Socket const&) = delete;
    int read(sockaddr_storage& source, unsigned char* data, int capacity);
    bool send(sockaddr_storage const& destination, unsigned char const* data, int length);
    unsigned port() const;
};

class Quic {
    struct Engine;
    std::unique_ptr<Engine> engine_;
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;

    struct ControlHooks {
        std::uint32_t implemented_features{};
        std::uint64_t network_generation{};
        bool initial_smoothing{};
        std::function<Time()> now; // Optional fake clock hook for deterministic tests.
        std::function<bool()> can_admit;
        std::function<std::uint64_t()> ineligible_code;
        // Called from the input worker. Reports pending local cancellation before
        // the network worker has consumed a pause, disconnect or profile edit.
        std::function<std::optional<std::uint64_t>(Profile::Id const&)> input_cancelled;
        std::function<void()> session_changed;
        std::function<void(std::uint64_t generation, protocol::DeviceId const& peer_id,
                           std::uint32_t grants)> on_simulated_input;
        std::function<void(std::uint64_t generation)> on_release_owned;
        std::function<void(std::uint64_t generation)> on_cancel_clipboard;
        receiver::ClipboardFactory clipboard_backend_factory;
        std::shared_ptr<receiver::ClipboardWorker> clipboard_worker;
        // Per-session InputSink factory. Live desktop supplies WindowsInputSink;
        // default stays null for simulation and automated tests.
        std::function<std::unique_ptr<receiver::InputSink>(std::uint64_t generation)> input_sink_factory;
        // Redacted local input failure hook (never carries typed content or keys).
        std::function<void(bool unresolved_release, std::uint64_t close_code)> on_input_failure;
    };

    // Legacy constructor for isolated transport tests (closes before admission).
    explicit Quic(Profile& profile, bool pairing);
    // Enrollment and control-session constructor driven by the listener worker.
    // No real Windows input or clipboard adapter is accessible from this class.
    Quic(Profile& profile, pairing::Window& window, std::string desktop_name,
         std::function<void()> pairing_changed, ControlHooks hooks = {});
    ~Quic();
    void pump(Socket& socket);
    void set_smoothing(bool enabled);
    bool wait_input_idle(std::chrono::milliseconds limit);
    size_t active() const;
    void set_pairing_open(bool open);
    void close_attempt(std::uint64_t attempt_id, std::uint64_t code);
    void close_all_pairing(std::uint64_t code);
    bool send_paired(std::uint64_t attempt_id, std::string const& desktop_name);

    // Session admission, monitoring and revocation API.
    void set_network_generation(std::uint64_t generation);
    bool session_occupied() const;
    receiver::SessionView session_snapshot() const;
    void close_session(std::uint64_t code);
    void close_session_if_peer(Profile::Id const& pin, std::uint64_t code);
    void close_session_if_grants_changed(Profile::Id const& pin, unsigned new_grants);
    void close_all_sessions(std::uint64_t code);
    std::uint64_t last_session_close_code() const;
    bool has_last_session_close() const;
};
} // namespace touchdroid::windows::network
